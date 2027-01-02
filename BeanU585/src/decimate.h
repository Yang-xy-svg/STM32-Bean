#pragma once
#include <stdint.h>
#include <stdbool.h>

// Single-channel 48 -> 16 kHz. Symmetric 103-tap linear phase FIR, 51 input
// samples of delay. Remez [0,6500,8000,24000] Hz, weights [1,5], normalise
// to unit DC, round to Q15, correct centre for exact DC. Quantised stopband
// below -60 dB. Preserve the normalized microphone's 24 bits until after
// filtering. sum(abs(taps))=65360, so the signed sum fits in 40 bits.
enum { DECIM_TAPS=103, DECIM_HALF=DECIM_TAPS/2 };
static const int16_t decim_coeff[DECIM_HALF+1]={
    -1,20,26,23,3,-22,-32,-15,21,47,37,-10,-60,-67,-14,63,100,55,
    -50,-131,-110,14,150,177,50,-146,-246,-144,106,306,268,-17,-340,
    -416,-132,325,578,358,-234,-740,-683,19,888,1169,423,-1006,
    -2039,-1493,1083,4937,8397,9778
};
typedef struct {
    int32_t data[2*DECIM_TAPS];
    unsigned pos;
    bool primed;
} Decimator;

static inline float decimate3(Decimator *d,const int32_t *words)
{
    // Extend the first sample at an independent clip boundary. A segment
    // boundary keeps the same history and phase as the unsplit stream.
    if (!d->primed) {
        for (unsigned i=0;i<2*DECIM_TAPS;++i) d->data[i]=words[0]>>8;
        d->pos=0;
        d->primed=true;
    }
    unsigned p=d->pos;
    for (unsigned i=0;i<3;++i) {
        d->data[p]=d->data[p+DECIM_TAPS]=words[i]>>8;
        if (++p==DECIM_TAPS) p=0;
    }
    d->pos=p;
    const int32_t *x=d->data+p;
    int64_t sum=(int64_t)decim_coeff[DECIM_HALF]*x[DECIM_HALF];
    for (unsigned i=0;i<DECIM_HALF;++i)
        sum+=(int64_t)decim_coeff[i]*(x[i]+x[DECIM_TAPS-1-i]);
    // Q15 taps times Q8 input. Convert via int32_t on the M33, keeping
    // 14 fractional bits in PCM16 units for the dialogue gain stage.
    return (int32_t)((sum+256)>>9)*(1.0f/16384.0f);
}
