/* Small HAL model for host tests of the actual asynchronous driver.
 * This file is never included by the Keil firmware target. */
#ifndef HOST_HAL_H
#define HOST_HAL_H
#define __MAIN_H
#include <stdint.h>
#define GPIO_PIN_13 (1U<<13)
#define GPIO_PIN_RESET 0
#define GPIO_PIN_SET 1
#define GPIO_MODE_OUTPUT_OD 1
#define GPIO_MODE_IT_RISING_FALLING 2
#define GPIO_NOPULL 0
#define GPIO_SPEED_FREQ_LOW 0
#define EXTI15_10_IRQn 40
#define CoreDebug_DEMCR_TRCENA_Msk 1
#define DWT_CTRL_CYCCNTENA_Msk 1
typedef struct { uint32_t Pin,Mode,Pull,Speed; } GPIO_InitTypeDef;
typedef struct { uint32_t IDR,ODR; } GPIO_TypeDef;
typedef struct { uint32_t IMR; } EXTI_TypeDef;
typedef struct { uint32_t DEMCR; } CoreDebug_TypeDef;
typedef struct { uint32_t CYCCNT,CTRL; } DWT_TypeDef;
extern GPIO_TypeDef host_gpio;
extern EXTI_TypeDef host_exti;
extern CoreDebug_TypeDef host_core;
extern DWT_TypeDef host_dwt;
extern uint32_t host_tick, SystemCoreClock;
#define GPIOC (&host_gpio)
#define EXTI (&host_exti)
#define CoreDebug (&host_core)
#define DWT (&host_dwt)
#define __HAL_RCC_GPIOC_CLK_ENABLE() ((void)0)
#define __HAL_RCC_SYSCFG_CLK_ENABLE() ((void)0)
#define __HAL_GPIO_EXTI_CLEAR_IT(pin) ((void)(pin))
static inline uint32_t HAL_GetTick(void) {return host_tick;}
static inline void HAL_NVIC_SetPriority(int irq,int pre,int sub) {(void)irq;(void)pre;(void)sub;}
static inline void HAL_NVIC_EnableIRQ(int irq) {(void)irq;}
static inline void HAL_GPIO_WritePin(GPIO_TypeDef *port,uint32_t pin,int state) {
 if(state)port->ODR|=pin;else port->ODR&=~pin;
}
static inline void HAL_GPIO_Init(GPIO_TypeDef *port,GPIO_InitTypeDef *g) {
 (void)port;if(g->Mode==GPIO_MODE_IT_RISING_FALLING)host_exti.IMR|=g->Pin;
}
#endif
