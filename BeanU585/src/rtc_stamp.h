#pragma once
#include "protocol.h"
#include "ff.h"
#include <string.h>

// R5.3 has no independent VBAT. After total power loss we can recover an
// ordering timestamp, not the elapsed time. Only the phone sets state 2.
enum { TIME_UNKNOWN=0, TIME_ESTIMATE=1, TIME_SYNCED=2 };
typedef struct {
    uint32_t seconds, sequence, saved;
    unsigned ticks, state, errors;
    bool pending;
    uint32_t retry_at;
} BeanClock;

static inline bool time_set(BeanClock *c,uint32_t seconds)
{
    if (seconds<1000000000u) return false;
    c->seconds=seconds;
    c->ticks=0;
    c->state=TIME_SYNCED;
    // Reconnecting in quick succession should not rewrite eMMC for every
    // clock acknowledgement. Always store a backwards correction, though.
    c->pending=!c->saved || seconds<c->saved || seconds-c->saved>=60u;
    c->retry_at=0;
    return true;
}

static inline void time_advance(BeanClock *c,uint32_t frames)
{
    uint32_t elapsed=frames/50;
    c->ticks+=frames%50;
    if (c->ticks>=50) { c->ticks-=50; ++elapsed; }
    if (!elapsed) return;
    c->seconds=elapsed>UINT32_MAX-c->seconds ? UINT32_MAX:c->seconds+elapsed;
    if (c->state!=TIME_UNKNOWN && c->seconds-c->saved>=1800u) c->pending=true;
}

static inline void time_tick(BeanClock *c)
{
    time_advance(c,1);
}

// Use only when both slots are absent or damaged. A recording name can
// recover a rough date, but it is never considered a trusted time source.
static inline void time_from_name(BeanClock *c,uint32_t latest)
{
    if (!c->saved && c->state==TIME_UNKNOWN && latest>=1000000000u) {
        c->seconds=latest;
        c->ticks=0;
        c->state=TIME_ESTIMATE;
        c->pending=true;
    }
}

static inline const char *time_path(unsigned slot)
{
    return slot ? "0:/BEAN/TIME1.BIN" : "0:/BEAN/TIME0.BIN";
}

// A torn inactive slot or bad CRC must not supersede the last good one.
// Never override a phone update received while storage was unavailable.
static inline void time_restore(BeanClock *c)
{
    uint32_t seq=0,stamp=0;
    for (unsigned slot=0;slot<2;++slot) {
        FIL f;
        uint8_t b[16];
        UINT got=0;
        FRESULT r=f_open(&f,time_path(slot),FA_READ);
        if (r==FR_NO_FILE) continue;
        if (r!=FR_OK) { ++c->errors; continue; }
        bool ok=f_size(&f)==sizeof b && f_read(&f,b,sizeof b,&got)==FR_OK && got==sizeof b;
        if (f_close(&f)!=FR_OK || !ok || memcmp(b,"BTM1",4) ||
            (get32(b+4)&1u)!=slot || get32(b+8)<1000000000u ||
            bean_crc(b,12)!=get32(b+12)) { ++c->errors; continue; }
        if (!stamp || (int32_t)(get32(b+4)-seq)>0) {
            seq=get32(b+4);
            stamp=get32(b+8);
        }
    }
    c->sequence=seq;
    c->saved=stamp;
    if (stamp && c->state!=TIME_SYNCED && stamp>c->seconds) {
        c->seconds=stamp;
        c->ticks=0;
        c->state=TIME_ESTIMATE;
    }
}

// Only called with idle audio, no directory scan and adequate power.
// Synchronise before touching the other slot. Avoid truncating unrelated
// content if an existing file occupies this reserved name.
static inline bool time_store(BeanClock *c)
{
    if (c->state==TIME_UNKNOWN) return false;
    uint32_t seq=c->sequence+1;
    uint8_t b[16]={'B','T','M','1'};
    put32(b+4,seq);
    put32(b+8,c->seconds);
    put32(b+12,bean_crc(b,12));
    FIL f;
    UINT written=0;
    bool ok=false;
    if (f_open(&f,time_path(seq&1u),FA_OPEN_ALWAYS|FA_READ|FA_WRITE)==FR_OK) {
        uint8_t magic[4];
        UINT got=0;
        if (!f_size(&f) || (f_size(&f)<=sizeof b &&
            f_read(&f,magic,sizeof magic,&got)==FR_OK && got==sizeof magic &&
            !memcmp(magic,b,sizeof magic) && f_lseek(&f,0)==FR_OK)) {
            ok=f_write(&f,b,sizeof b,&written)==FR_OK && written==sizeof b && f_sync(&f)==FR_OK;
        }
        if (f_close(&f)!=FR_OK) ok=false;
    }
    if (ok) {
        c->sequence=seq;
        c->saved=c->seconds;
        c->pending=false;
        c->retry_at=0;
    } else {
        ++c->errors;
        c->retry_at=c->seconds+60u;
    }
    return ok;
}
