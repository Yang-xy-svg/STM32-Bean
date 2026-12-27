#pragma once
#include "bean_wav.h"

typedef struct {
    int prediction, index;
    unsigned used;
    uint8_t block[IMA_BLOCK];
} Ima;
void ima_push(Ima *state, int sample);
