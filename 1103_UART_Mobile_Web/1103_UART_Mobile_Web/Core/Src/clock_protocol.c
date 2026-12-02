#include "clock_protocol.h"

int Clock_Validate(const ClockDateTime *v)
{
    static const uint8_t days[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    unsigned year, max_day;
    if (v->year > 99 || v->month < 1 || v->month > 12 ||
        v->weekday < 1 || v->weekday > 7 || v->hour > 23 ||
        v->minute > 59 || v->second > 59) return 0;
    year = 2000U + v->year;
    max_day = days[v->month - 1];
    if (v->month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
        max_day++;
    return v->day >= 1 && v->day <= max_day;
}

int ClockParser_Push(ClockParser *p, uint8_t byte, ClockDateTime *result)
{
    ClockDateTime candidate;
    p->ack = (uint8_t)(p->ack + 1U);
    p->bytes[p->pos++] = byte;
    if (p->pos != 7) return 0;
    p->pos = 0;
    candidate.year = p->bytes[0]; candidate.month = p->bytes[1];
    candidate.day = p->bytes[2]; candidate.weekday = p->bytes[3];
    candidate.hour = p->bytes[4]; candidate.minute = p->bytes[5];
    candidate.second = p->bytes[6];
    if (!Clock_Validate(&candidate)) return -1;
    *result = candidate;
    return 1;
}

void Clock_Tick(volatile ClockDateTime *v)
{
    static const uint8_t days[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    unsigned full_year, max_day;
    /* Do not wrap 2099 into 2000 and silently display a false century. */
    if (v->year == 99 && v->month == 12 && v->day == 31 &&
        v->hour == 23 && v->minute == 59 && v->second == 59) return;
    if (++v->second == 60) {
        v->second = 0;
        if (++v->minute == 60) {
            v->minute = 0;
            if (++v->hour == 24) {
                v->hour = 0;
                v->weekday = (uint8_t)(v->weekday % 7U + 1U);
                full_year = 2000U + v->year;
                max_day = days[v->month - 1U];
                if (v->month == 2 && ((full_year % 4 == 0 && full_year % 100 != 0) || full_year % 400 == 0)) max_day++;
                if (++v->day > max_day) {
                    v->day = 1;
                    if (++v->month == 13) {v->month = 1;v->year++;}
                }
            }
        }
    }
    /* Real-time extension: calendar and weekday advance at midnight. */
}
