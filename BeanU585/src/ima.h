#pragma once
#include <stdint.h>

enum { IMA_RATE=16000, IMA_HEADER=60, IMA_BLOCK=256, IMA_SAMPLES=505 };
typedef struct {
    int prediction, index;
    unsigned used;
    uint8_t block[IMA_BLOCK];
} Ima;
void ima_header(uint8_t *header, unsigned samples, unsigned bytes);
void ima_push(Ima *state, int sample);
