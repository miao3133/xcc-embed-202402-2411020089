#ifndef APP_H
#define APP_H
#include "main.h"
#include "clock_protocol.h"
extern volatile ClockDateTime app_clock;
extern volatile uint32_t uart_bytes, uart_frames, uart_invalid_frames;
extern volatile uint32_t uart_errors, uart_overflows, uart_tx_errors;
extern volatile uint32_t uart_rearm_errors;
extern volatile uint8_t uart_desynced;
void App_Init(void);
void App_Task(void);
#endif
