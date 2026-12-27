#include "ima.h"

// Microsoft WAV IMA ADPCM mono. Independent blocks, low nibble first.
static const int steps[89]={
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,
    34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
    157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,
    724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
    3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,
    15289,16818,18500,20350,22385,24623,27086,29794,32767
};

void ima_push(Ima *s, int x)
{
    static const int change[8]={-1,-1,-1,-1,2,4,6,8};
    if (!s->used) {
        s->prediction=x;
        put32(s->block,(uint16_t)x | ((unsigned)s->index<<16));
        s->used=1;
        return;
    }
    int d=x-s->prediction, sign=d<0 ? 8 : 0;
    if (sign) d=-d;
    int step=steps[s->index], diff=step>>3, code=0;
    for (int bit=4;bit;bit>>=1,step>>=1) {
        if (d>=step) { code|=bit; d-=step; diff+=step; }
    }
    s->prediction += sign ? -diff : diff;
    if (s->prediction>32767) s->prediction=32767;
    if (s->prediction< -32768) s->prediction=-32768;
    s->index+=change[code];
    if (s->index<0) s->index=0;
    if (s->index>88) s->index=88;
    unsigned n=s->used++ - 1;
    if (n&1) s->block[4+n/2] |= (uint8_t)((code|sign)<<4);
    else s->block[4+n/2]=(uint8_t)(code|sign);
}
