#pragma once
#include <stdint.h>
#include <math.h>

// File audio only. One complete 20 ms frame at 16 kHz is already available
// from the recorder. No lookahead into the next DMA frame or delayed tail.
enum { DIALOGUE_FRAME=320 };
typedef struct {
    float hp1,hp2,eq1,eq2;
    float activity,gain;
} Dialogue;

static inline void dialogue_reset(Dialogue *d)
{
    *d=(Dialogue){.gain=48.0f};
}

static inline void dialogue_process(Dialogue *d,float *pcm)
{
    float energy=0.0f,peak=0.0f;
    for (unsigned i=0;i<DIALOGUE_FRAME;i++) {
        // Transposed DF-II. Butterworth HP 210 Hz, then a broad +8 dB
        // bell at 2.2 kHz (Q=0.70) for consonants.
        float x=pcm[i],h=0.943353481f*x+d->hp1;
        d->hp1=-1.886706961f*x+1.883495555f*h+d->hp2;
        d->hp2=0.943353481f*x-0.889918368f*h;
        float y=1.385884024f*h+d->eq1;
        d->eq1=-0.967374335f*h+0.967374335f*y+d->eq2;
        d->eq2=0.103649031f*h-0.489533055f*y;
        pcm[i]=y;
        energy+=y*y;
        if (fabsf(y)>peak) peak=fabsf(y);
    }

    // RMS in signed 16-bit units. Ease off in room tone, without muting
    // quiet syllables. This envelope never participates in the voice gate.
    float rms=sqrtf(energy*(1.0f/DIALOGUE_FRAME));
    float active=(rms-8.5f)/5.0f;
    if (active<0.0f) active=0.0f;
    if (active>1.0f) active=1.0f;
    d->activity+=(active-d->activity)*(active>d->activity ? 0.86f : 0.085f);
    // At 14 RMS, sustained weak speech reaches about -18 dBFS.
    // Transition smoothly to stronger compression for a nearby talker.
    float target=48.0f+268.0f*d->activity;
    if (rms>12.0f) {
        float ratio=sqrtf(12.0f/rms);
        target*=ratio*(0.55f+0.45f*ratio);
    }
    if (target*rms>6500.0f) target=6500.0f/rms;
    if (target*peak>32000.0f) target=32000.0f/peak;
    float gain=d->gain;
    // Don't turn up room tone quickly in the gaps between syllables.
    float rate=target<gain ? 1.0f : 0.015f+0.63f*active;
    float end=gain+rate*(target-gain);
    unsigned ramp=end<gain ? 48u : DIALOGUE_FRAME;
    float step=(end-gain)/(float)ramp;
    for (unsigned i=0;i<DIALOGUE_FRAME;i++) {
        if (i<ramp) gain+=step;
        float v=pcm[i]*gain;
        // An impact can arrive before the 3 ms attenuation ramp finishes.
        // Soft knee with headroom for the ADPCM decoder's reconstruction.
        float over=fabsf(v)-16500.0f;
        if (over>0.0f) {
            float limited=16500.0f+over*8000.0f/(8000.0f+over);
            v=v<0.0f ? -limited : limited;
        }
        pcm[i]=v;
    }
    d->gain=end;
}

static inline int16_t dialogue_sample(float v)
{
    return (int16_t)(v+(v<0.0f ? -0.5f : 0.5f));
}
