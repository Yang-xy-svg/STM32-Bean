#pragma once
#include "protocol.h"
#include <string.h>

// Fixed on-disk format emitted by BeanU585 and consumed by the A4 bridge.
enum { IMA_RATE=16000, IMA_HEADER=60, IMA_BLOCK=256, IMA_SAMPLES=505 };

static inline void ima_header(uint8_t *h, unsigned samples, unsigned bytes)
{
    memcpy(h,"RIFF",4);
    put32(h+4,IMA_HEADER-8+bytes);
    memcpy(h+8,"WAVEfmt ",8);
    put32(h+16,20);
    put32(h+20,0x00010011);
    put32(h+24,IMA_RATE);
    put32(h+28,IMA_RATE*IMA_BLOCK/IMA_SAMPLES);
    put32(h+32,(4u<<16)|IMA_BLOCK);
    put32(h+36,(IMA_SAMPLES<<16)|2u);
    memcpy(h+40,"fact",4);
    put32(h+44,4);
    put32(h+48,samples);
    memcpy(h+52,"data",4);
    put32(h+56,bytes);
}

// Only for published recordings. A .tmp header can legitimately be stale.
static inline bool bean_wav_header_ok(const uint8_t *h,size_t n,uint32_t total)
{
    if (n<IMA_HEADER || total<IMA_HEADER+IMA_BLOCK) return false;
    uint32_t data=total-IMA_HEADER, count=get32(h+48);
    if (data%IMA_BLOCK || !count || (count-1)/IMA_SAMPLES+1!=data/IMA_BLOCK)
        return false;
    uint8_t expected[IMA_HEADER];
    ima_header(expected,count,data);
    return !memcmp(h,expected,sizeof expected);
}
