#pragma once
#include <stdbool.h>
#include <stdint.h>

// Android requests high priority for a file and restores balanced priority
// afterwards. Give it time to do so before suggesting a different interval.
typedef enum { LINK_WAIT, LINK_IDLE, LINK_FAST } LinkMode;
typedef struct {
    LinkMode requested;
    int64_t last_chunk_us;
    int64_t next_request_us;
} LinkPolicy;

enum {
    FAST_ADV_MS = 10000,
    STATUS_IDLE_MS = 1500,  // AudioAPP falls back to a read after 2 seconds.
    STATUS_RECORD_MS = 500,
    WAIT_IDLE_US = 6000000,
    FILE_GAP_US = 2500000
};

// The recorder restores standalone key handling after 1500 ms without a poll.
// Keep a full extra poll in reserve, and return to fast polls on any activity.
static inline unsigned a4_poll_ms(int64_t now,int64_t active,bool recording)
{
    return recording || now-active<WAIT_IDLE_US ? 250:700;
}

static inline void policy_begin(LinkPolicy *p, int64_t now)
{
    *p = (LinkPolicy){ .last_chunk_us = -FILE_GAP_US, .next_request_us = now + WAIT_IDLE_US };
}

static inline void policy_chunk(LinkPolicy *p, int64_t now)
{
    if (now - p->last_chunk_us >= FILE_GAP_US) {
        p->requested = LINK_WAIT;
        p->next_request_us = now + 1000000;
    }
    p->last_chunk_us = now;
}

// Called only on an authenticated connection, on the NimBLE host thread.
// Never ask repeatedly if the phone declines. A new transfer rearms the policy.
static inline LinkMode policy_request(LinkPolicy *p, int64_t now, uint16_t interval,
                                      uint16_t latency)
{
    if (now < p->next_request_us) return LINK_WAIT;
    bool transferring = now - p->last_chunk_us < FILE_GAP_US;
    if (!transferring && p->last_chunk_us >= 0 && now - p->last_chunk_us < WAIT_IDLE_US)
        return LINK_WAIT;
    LinkMode desired = transferring ? LINK_FAST : LINK_IDLE;
    if (p->requested == desired) return LINK_WAIT;
    p->requested = desired;
    if (transferring && interval <= 24 && latency == 0) return LINK_WAIT;
    if (!transferring && interval >= 60) return LINK_WAIT;
    return desired;
}
