#pragma once
#include "stm32u585xx.h"

// R5.3 routes one microphone to both ADF and MDF. PB3 is the only
// clock driver. Leave the two parallel MDF inputs in high impedance.
// The same ADF DMA timeline now supplies both detection and recording.
static inline void r53_mic_pins(void)
{
    GPIOB->MODER |= 15u<<2;   // PB1/PB2 analog, MDF disabled
    GPIOB->PUPDR &= ~(0xffu<<2);
    GPIOB->AFR[0] = (GPIOB->AFR[0] & ~(0xffu << 12)) | (0x33u << 12);
    GPIOB->OSPEEDR = (GPIOB->OSPEEDR & ~(3u << 6)) | (2u << 6);
    GPIOB->MODER = (GPIOB->MODER & ~(0xfu << 6)) | (0xau << 6);
}
