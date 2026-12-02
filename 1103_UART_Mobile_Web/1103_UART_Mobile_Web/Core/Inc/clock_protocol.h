#ifndef CLOCK_PROTOCOL_H
#define CLOCK_PROTOCOL_H
#include <stdint.h>

typedef struct {
    uint8_t year, month, day, weekday, hour, minute, second;
} ClockDateTime;

typedef struct {
    uint8_t bytes[7];
    uint8_t pos;
    uint8_t ack;
} ClockParser;

/* Returns 1 for a valid complete packet, -1 for an invalid complete packet,
 * and 0 while collecting. ACK counts bytes independently of packet position. */
int ClockParser_Push(ClockParser *parser, uint8_t byte, ClockDateTime *result);
int Clock_Validate(const ClockDateTime *value);
void Clock_Tick(volatile ClockDateTime *value);
#endif
