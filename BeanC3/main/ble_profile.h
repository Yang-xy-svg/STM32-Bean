#pragma once
#include <stdbool.h>
#include <stdint.h>

// 6e40000x-b5a3-f393-e0a9-e50e24dcca9e in NimBLE's little-endian wire order.
#define BEAN_NUS_UUID(x) 0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0, \
                         0x93,0xf3,0xa3,0xb5,(x),0x00,0x40,0x6e

// Each transport has its own CCCD. Only the writer receives a binary reply.
enum { CHANNEL_NONE=0, CHANNEL_FFF=1, CHANNEL_NUS=2 };
typedef struct {
    uint8_t subscribed, active, fragment;
} BleRoute;

static inline bool route_accept(const BleRoute *r,uint8_t channel)
{
    return (r->subscribed & channel) && (!r->active || r->active==channel) &&
           (!r->fragment || r->fragment==channel);
}

// True when the current transport was removed and its session must be cleared.
static inline bool route_subscribe(BleRoute *r,uint8_t channel,bool enabled)
{
    if (enabled) { r->subscribed|=channel; return false; }
    r->subscribed&=~channel;
    if (channel!=r->active && channel!=r->fragment) return false;
    r->active=r->fragment=CHANNEL_NONE;
    return true;
}
