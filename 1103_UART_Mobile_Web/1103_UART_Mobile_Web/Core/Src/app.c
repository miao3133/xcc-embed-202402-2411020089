/* Lab 7: Chapter 11 peripherals + Chapter 17 asynchronous DHT11 adapter.
 * IRQs only capture bytes/edges, tick time, or scan one digit. All validation,
 * debounce, UART replies, and LCD work happen in the foreground. */
#include "app.h"
#include "tim.h"
#include "usart.h"
#include "lcd.h"
#include "dht11.h"
#include <stdio.h>
#include <string.h>

#define RX_SIZE 128U
#define RX_MASK (RX_SIZE - 1U)
static volatile uint8_t rx_queue[RX_SIZE];
static volatile uint16_t rx_head, rx_tail;
static uint8_t rx_byte;
static ClockParser parser;
volatile ClockDateTime app_clock;
static uint32_t reported_samples;
volatile uint32_t uart_bytes, uart_frames, uart_invalid_frames;
volatile uint32_t uart_errors, uart_overflows, uart_tx_errors, uart_rearm_errors;
volatile uint8_t uart_desynced;
static volatile uint8_t key_pending[3];
static volatile uint32_t key_edge_ms[3];
static uint8_t key_latched[3], key_releasing[3];
static uint32_t key_release_ms[3];
static const uint8_t segments[10] = {0xc0,0xf9,0xa4,0xb0,0x99,0x92,0x82,0xf8,0x80,0x90};
static const uint8_t digit_select[6] = {0xfe,0xfd,0xfb,0xf7,0xef,0xdf};
static const char * const weekdays[7] = {
    "Monday","Tuesday","Wednesday","Thursday","Friday","Saturday","Sunday"
};
static ClockDateTime last_drawn;
static uint8_t first_draw = 1;
static uint32_t last_sensor_count = 0xffffffffU;
static uint8_t last_uart_fault = 0xff;

static ClockDateTime clock_snapshot(void)
{
    ClockDateTime snapshot;
    uint32_t was_enabled = NVIC_GetEnableIRQ(TIM6_DAC_IRQn);
    HAL_NVIC_DisableIRQ(TIM6_DAC_IRQn);
    snapshot = app_clock;
    if (was_enabled) HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn);
    return snapshot;
}

static void clock_commit(const ClockDateTime *value)
{
    /* Protect the scan snapshot too; USART and DHT11 IRQs remain enabled. */
    HAL_NVIC_DisableIRQ(TIM7_IRQn);
    HAL_NVIC_DisableIRQ(TIM6_DAC_IRQn);
    app_clock = *value;
    /* Start a full second after calibration rather than accepting an old tick. */
    __HAL_TIM_SET_COUNTER(&htim6, 0);
    __HAL_TIM_CLEAR_FLAG(&htim6, TIM_FLAG_UPDATE);
    HAL_NVIC_ClearPendingIRQ(TIM6_DAC_IRQn);
    __DMB();
    HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn);
    HAL_NVIC_EnableIRQ(TIM7_IRQn);
}

static void uart_line(const char *line)
{
    if (HAL_UART_Transmit(&huart1,(uint8_t *)line,(uint16_t)strlen(line),20) != HAL_OK) uart_tx_errors++;
}

static void uart_task(void)
{
    ClockDateTime candidate;
    int result;
    char line[32];
    uint8_t byte;
    uint16_t tail;
    if (uart_desynced) {
        HAL_NVIC_DisableIRQ(USART1_IRQn);
        rx_tail = rx_head;
        parser.pos = 0;
        uart_desynced = 0;
        HAL_NVIC_EnableIRQ(USART1_IRQn);
        uart_line("ERR,UART,1\n");
    }
    if (huart1.RxState == HAL_UART_STATE_READY &&
        HAL_UART_Receive_IT(&huart1,&rx_byte,1) != HAL_OK) uart_rearm_errors++;
    tail = rx_tail;
    if (tail == rx_head) return;
    __DMB();
    byte = rx_queue[tail];
    __DMB();
    rx_tail = (uint16_t)((tail + 1U) & RX_MASK);
    uart_bytes++;
    result = ClockParser_Push(&parser,byte,&candidate);
    if (result > 0) {clock_commit(&candidate);uart_frames++;}
    else if (result < 0) uart_invalid_frames++;
    snprintf(line,sizeof line,"ACK,%u\n",parser.ack);
    uart_line(line);
    if (result) uart_line(result > 0 ? "TIME,OK\n" : "TIME,INVALID\n");
}

static void report_task(void)
{
    char line[80];
    uint32_t count = dht11.successes + dht11.failures;
    if (count == reported_samples) return;
    reported_samples = count;
    if (!dht11.status && dht11.valid) {
        snprintf(line,sizeof line,"ENV,%lu,%s%u.%u,%u.%u,OK\n",
            (unsigned long)count,(dht11.raw[3]&0x80)?"-":"",
            dht11.raw[2],dht11.raw[3]&0x7f,dht11.raw[0],dht11.raw[1]);
    } else snprintf(line,sizeof line,"ERR,DHT11,%u\n",dht11.status);
    uart_line(line);
}

static void init_build_clock(void)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    static const unsigned offsets[] = {0,3,2,5,0,3,5,1,4,6,2,4};
    const char *d=__DATE__, *t=__TIME__;
    unsigned month, year, weekday;
    for(month=0;month<12;month++) if(!memcmp(months+month*3,d,3)) break;
    app_clock.year=(uint8_t)((d[9]-'0')*10+d[10]-'0');
    app_clock.month=(uint8_t)(month+1);
    app_clock.day=(uint8_t)((d[4]==' '?0:d[4]-'0')*10+d[5]-'0');
    app_clock.hour=(uint8_t)((t[0]-'0')*10+t[1]-'0');
    app_clock.minute=(uint8_t)((t[3]-'0')*10+t[4]-'0');
    app_clock.second=(uint8_t)((t[6]-'0')*10+t[7]-'0');
    year=2000U+app_clock.year;
    if(month<2) year--;
    weekday=(year+year/4-year/100+year/400+offsets[month]+app_clock.day)%7;
    app_clock.weekday=(uint8_t)(weekday?weekday:7);
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *uart)
{
    uint16_t head, next;
    if (uart->Instance != USART1) return;
    head = rx_head;
    next = (uint16_t)((head + 1U) & RX_MASK);
    if (next != rx_tail) {
        rx_queue[head] = rx_byte;
        __DMB();
        rx_head = next;
    } else {
        uart_overflows++;
        uart_desynced = 1; /* The foreground resets uncertainty; host probes grouping before clock set. */
    }
    if (HAL_UART_Receive_IT(uart, &rx_byte, 1) != HAL_OK) uart_rearm_errors++;
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *uart)
{
    if (uart->Instance != USART1) return;
    uart_errors++;
    uart_desynced = 1;
    /* HAL clears the error flags before calling this callback. For ORE it
     * also ends reception; other errors can leave a valid receive active. */
    if (uart->RxState == HAL_UART_STATE_READY &&
        HAL_UART_Receive_IT(uart, &rx_byte, 1) != HAL_OK) uart_rearm_errors++;
}

void HAL_GPIO_EXTI_Callback(uint16_t pin)
{
    unsigned i;
    for (i = 0; i < 3; i++) {
        if (pin == (uint16_t)(1U << i)) {
            key_edge_ms[i] = HAL_GetTick();
            key_pending[i] = 1;
        }
    }
}

static void keys_task(void)
{
    uint32_t now = HAL_GetTick();
    unsigned i;
    for (i = 0; i < 3; i++) {
        uint16_t pin = (uint16_t)(1U << i);
        uint8_t down = HAL_GPIO_ReadPin(GPIOE, pin) == GPIO_PIN_RESET;
        if (key_pending[i] && (uint32_t)(now - key_edge_ms[i]) >= 20U) {
            key_pending[i] = 0;
            if (down && !key_latched[i]) {
                HAL_NVIC_DisableIRQ(TIM6_DAC_IRQn);
                if (i == 0) app_clock.hour = (uint8_t)((app_clock.hour + 1U) % 24U);
                if (i == 1) app_clock.minute = (uint8_t)((app_clock.minute + 1U) % 60U);
                if (i == 2) app_clock.second = (uint8_t)((app_clock.second + 1U) % 60U);
                HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn);
                key_latched[i] = 1;
            }
        }
        if (down) key_releasing[i] = 0;
        else if (!key_releasing[i]) {
            key_release_ms[i] = now;
            key_releasing[i] = 1;
        } else if ((uint32_t)(now - key_release_ms[i]) >= 20U) key_latched[i] = 0;
    }
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *timer)
{
    static uint8_t index;
    static ClockDateTime scan;
    uint8_t digit, code;
    if (timer->Instance == TIM6) Clock_Tick(&app_clock);
    if (timer->Instance != TIM7) return;
    if (index == 0) scan = clock_snapshot();
    switch (index) {
    case 0: digit = scan.hour / 10; break;
    case 1: digit = scan.hour % 10; break;
    case 2: digit = scan.minute / 10; break;
    case 3: digit = scan.minute % 10; break;
    case 4: digit = scan.second / 10; break;
    default: digit = scan.second % 10; break;
    }
    code = segments[digit];
    if (index == 1 || index == 3) code &= 0x7f;
    *(volatile uint16_t *)0x68000000UL = (uint16_t)((digit_select[index] << 8) | code);
    index = (uint8_t)((index + 1U) % 6U);
}

static void draw_center(uint16_t y, const char *text)
{
    uint16_t width = (uint16_t)(strlen(text) * 8U);
    uint16_t x = (width < lcddev.width) ? (lcddev.width - width) / 2U : 0;
    LCD_ShowString(x, y, (const u8 *)text, BLUE, WHITE, 16, 0);
}

static void display_task(void)
{
    ClockDateTime now = clock_snapshot();
    char line[40];
    uint32_t sensor_count = dht11.successes + dht11.failures;
    if (first_draw || now.hour != last_drawn.hour || now.minute != last_drawn.minute || now.second != last_drawn.second) {
        snprintf(line, sizeof line, " %02u:%02u:%02u ", now.hour, now.minute, now.second);
        LCD_ShowString(80,64,(const u8 *)line,RED,GREEN,32,0);
    }
    if (first_draw || now.year != last_drawn.year || now.month != last_drawn.month ||
        now.day != last_drawn.day || now.weekday != last_drawn.weekday) {
        snprintf(line,sizeof line,"20%02u-%02u-%02u %s",now.year,now.month,now.day,weekdays[now.weekday-1]);
        LCD_Fill(0,100,lcddev.width,116,WHITE);
        draw_center(100,line);
    }
    last_drawn = now;
    first_draw = 0;
    if (sensor_count != last_sensor_count) {
        last_sensor_count = sensor_count;
        LCD_Fill(0,120,lcddev.width,168,BLUE);
        if (dht11.valid) {
            snprintf(line,sizeof line,"TEMP: %s%u.%u C",(dht11.raw[3]&0x80)?"-":"",dht11.raw[2],dht11.raw[3]&0x7f);
            LCD_ShowString(16,120,(const u8 *)line,WHITE,BLUE,24,0);
            snprintf(line,sizeof line,"HUMI: %u.%u %%RH",dht11.raw[0],dht11.raw[1]);
        } else {
            LCD_ShowString(16,120,(const u8 *)"TEMP: --.- C",WHITE,BLUE,24,0);
            snprintf(line,sizeof line,"HUMI: --.- %%RH");
        }
        LCD_ShowString(16,144,(const u8 *)line,WHITE,BLUE,24,0);
        LCD_Fill(0,208,lcddev.width,224,BLUE);
        if (!sensor_count) snprintf(line,sizeof line,"DHT11: WAIT (2.1s)");
        else if (!dht11.status) snprintf(line,sizeof line,"DHT11: OK");
        else snprintf(line,sizeof line,"DHT11: ERR %u %s",dht11.status,dht11.valid?"(last valid)":"(no data)");
        LCD_ShowString(16,208,(const u8 *)line,WHITE,BLUE,16,0);
    }
    if (uart_desynced != last_uart_fault) {
        last_uart_fault = uart_desynced;
        LCD_Fill(0,184,lcddev.width,200,BLUE);
        if (uart_desynced) LCD_ShowString(16,184,(const u8 *)"UART loss: reset then resend",YELLOW,BLUE,16,0);
    }
}

void App_Init(void)
{
    init_build_clock();
    LCD_Init();
    LCD_Clear(WHITE);
    LCD_Fill(0,120,lcddev.width,lcddev.height,BLUE);
    draw_center(24,"Serial + Web ENV Monitor");
    DHT11_Init();
    __HAL_TIM_CLEAR_FLAG(&htim6,TIM_FLAG_UPDATE);
    __HAL_TIM_CLEAR_FLAG(&htim7,TIM_FLAG_UPDATE);
    if (HAL_TIM_Base_Start_IT(&htim6) != HAL_OK || HAL_TIM_Base_Start_IT(&htim7) != HAL_OK) Error_Handler();
    if (HAL_UART_Receive_IT(&huart1,&rx_byte,1) != HAL_OK) Error_Handler();
    uart_line("Hello World! Lab7\n");
    display_task();
}

void App_Task(void)
{
    uart_task();
    keys_task();
    DHT11_Task();
    report_task();
    display_task();
}
