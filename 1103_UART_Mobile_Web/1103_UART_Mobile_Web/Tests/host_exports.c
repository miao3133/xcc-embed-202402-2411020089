#include "host_hal.h"
#include "clock_protocol.h"
#include "dht11.h"
GPIO_TypeDef host_gpio;
EXTI_TypeDef host_exti;
CoreDebug_TypeDef host_core;
DWT_TypeDef host_dwt;
uint32_t host_tick, SystemCoreClock=168000000;
#define API __declspec(dllexport)
API int test_validate(const ClockDateTime *v) {return Clock_Validate(v);}
API int test_push(ClockParser *p,uint8_t b,ClockDateTime *v) {return ClockParser_Push(p,b,v);}
API void test_tick(ClockDateTime *v) {Clock_Tick(v);}
API void test_sensor_init(uint32_t ms) {host_tick=ms;DHT11_Init();}
API void test_sensor_task(uint32_t ms) {host_tick=ms;DHT11_Task();}
API void test_edge(uint32_t cycle,int high) {
 host_dwt.CYCCNT=cycle;host_gpio.IDR=high?GPIO_PIN_13:0;DHT11_EdgeIRQ();
}
API void test_sensor_state(DHT11_State *v) {*v=dht11;}
