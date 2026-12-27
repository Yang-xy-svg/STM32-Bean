#pragma once
#include <stdint.h>
#include <stdbool.h>

// Private display only. The phone still performs authenticated passkey
// entry. Never place these digits in a BLE characteristic or a log.
typedef struct {
    uint32_t since, code;
    bool active, started;
} PairDisplay;

static inline bool pair_led(PairDisplay *d, uint32_t frame, bool normal)
{
    if (!d->active) return normal;
    if (!d->started) {
        d->since=frame;
        d->started=true;
    }
    uint32_t tick=frame-d->since;
    if (tick>=1400) {
        *d=(PairDisplay){0};
        return normal;
    }
    if (tick<25) return false;
    tick-=25;
    for (;;) {
        for (unsigned place=100000;place;place/=10) {
            unsigned digit=d->code/place%10u;
            unsigned width=digit ? 14u*digit : 35u;
            if (tick<width) return !digit || tick%14u<7u;
            tick-=width;
            if (tick<32) return false;
            tick-=32;
        }
        if (tick<80) return false;
        tick-=80;
    }
}
