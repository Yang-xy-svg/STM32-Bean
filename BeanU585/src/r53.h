#pragma once
#include "stm32u585xx.h"
#include "clock_plan.h"
#include <stdbool.h>

// Recorder R5.3 LQFP64. Pins are given as masks on their documented port.
#define KEY_N      (1u<<0) // PA0
#define PWR_HOLD   (1u<<1) // PA1
#define LED_PWR    (1u<<8) // PA8, green
#define LED_REC    (1u<<9) // PA9, red
#define BAT_EN     (1u<<2) // PC2
#define VBUS_N     (1u<<1) // PC1
#define ESP_EN     (1u<<4) // PC4
#define CHG_MASK   (3u<<12) // PB12, PB13

// Before scatter loading. Do not read globals here.
static inline void r53_hold(void)
{
    RCC->AHB2ENR1 |= RCC_AHB2ENR1_GPIOAEN;
    (void)RCC->AHB2ENR1;
    GPIOA->BSRR=PWR_HOLD;
    GPIOA->MODER=(GPIOA->MODER&~(3u<<2))|(1u<<2);
    __DSB();
}

static inline void r53_gpio(void)
{
    RCC->AHB2ENR1 |= RCC_AHB2ENR1_GPIOBEN|RCC_AHB2ENR1_GPIOCEN;
    (void)RCC->AHB2ENR1;
    GPIOA->BSRR=(LED_PWR|LED_REC)<<16;
    GPIOA->OTYPER &= ~(LED_PWR|LED_REC);
    GPIOA->MODER=(GPIOA->MODER&~(3u|(15u<<16)))|(5u<<16);
    GPIOA->PUPDR &= ~3u; // external R27
    GPIOB->MODER &= ~(15u<<24);
    GPIOB->PUPDR &= ~(15u<<24);
    GPIOC->BSRR=(BAT_EN|ESP_EN)<<16;
    GPIOC->MODER=(GPIOC->MODER&~0x33fu)|3u|(1u<<4)|(1u<<8);
    GPIOC->PUPDR &= ~0x33fu;
    // PA2/3 are test points, not wired to U3. PA13/14 remain SWD.
}

static inline bool r53_wait(volatile uint32_t *reg,unsigned mask,bool set)
{
    for (unsigned i=0;i<30000;i++) if (((*reg & mask)!=0)==set) return true;
    return false;
}

// PC0 = ADC1_IN1, 100k/100k divider, gated by PC2. Leave board trim
// neutral until compared against a meter at two voltages on the actual PCB.
#include "power.h"
#ifndef R53_BAT_GAIN_PPM
#define R53_BAT_GAIN_PPM 1000000u
#endif
#ifndef R53_BAT_OFFSET_MV
#define R53_BAT_OFFSET_MV 0
#endif
_Static_assert(R53_BAT_GAIN_PPM>=950000u && R53_BAT_GAIN_PPM<=1050000u, "battery gain");
_Static_assert(R53_BAT_OFFSET_MV>=-100 && R53_BAT_OFFSET_MV<=100, "battery offset");

static inline unsigned r53_channel(unsigned channel)
{
    if (!r53_wait(&ADC1->CR,ADC_CR_ADSTART,false)) return 0;
    ADC1->SQR1=channel<<ADC_SQR1_SQ1_Pos;
    unsigned sum=0,lo=16383,hi=0;
    for (unsigned i=0;i<8;i++) {
        ADC1->ISR=ADC_ISR_EOC|ADC_ISR_EOS|ADC_ISR_OVR;
        ADC1->CR |= ADC_CR_ADSTART;
        if (!r53_wait(&ADC1->ISR,ADC_ISR_EOS,true) || (ADC1->ISR&ADC_ISR_OVR)) return 0;
        unsigned raw=ADC1->DR;
        if (!i) continue;  // first conversion after switching input
        if (raw<lo) lo=raw;
        if (raw>hi) hi=raw;
        sum+=raw;
    }
    return (sum-lo-hi+2)/5;
}

static inline unsigned r53_battery_mv(unsigned *rail)
{
    unsigned mv=0;
    *rail=0;
    // STM32U585 VREFINT_CAL is not half-word aligned. Read as two bytes.
    const volatile uint8_t *cal=(const volatile uint8_t *)0x0BFA07A5UL;
    unsigned factory=cal[0]|((unsigned)cal[1]<<8);
    PWR->SVMCR |= PWR_SVMCR_ASV;
    RCC->CCIPR3=(RCC->CCIPR3&~RCC_CCIPR3_ADCDACSEL)|RCC_CCIPR3_ADCDACSEL_2;
    RCC->AHB2ENR1 |= RCC_AHB2ENR1_ADC12EN;
    (void)RCC->AHB2ENR1;
    RCC->AHB2RSTR1 |= RCC_AHB2RSTR1_ADC12RST;
    RCC->AHB2RSTR1 &= ~RCC_AHB2RSTR1_ADC12RST;
    ADC12_COMMON->CCR=ADC_CCR_PRESC_0|ADC_CCR_VREFEN; // HSI16 / 2
    ADC1->CR=ADC_CR_ADVREGEN;
    if (!r53_wait(&ADC1->ISR,ADC_ISR_LDORDY,true)) goto done;
    ADC1->CR |= ADC_CR_ADCAL;
    if (!r53_wait(&ADC1->CR,ADC_CR_ADCAL,false)) goto done;
    // ST LL specifies >=4 ADC clocks after calibration. Also allow at
    // least 30 us for internal reference settling at the run frequency.
    for (unsigned i=0;i<BEAN_SYSCLK_HZ/30000u;i++) __NOP();
    ADC1->PCSEL=ADC_PCSEL_PCSEL_0|ADC_PCSEL_PCSEL_1;
    ADC1->SMPR1=ADC_SMPR1_SMP0|ADC_SMPR1_SMP1;
    ADC1->CR |= ADC_CR_ADEN;
    if (!r53_wait(&ADC1->ISR,ADC_ISR_ADRDY,true)) goto done;
    unsigned ref=r53_channel(0);
    if (!ref) goto done;
    mv=power_convert_mv(r53_channel(1),ref,factory,R53_BAT_GAIN_PPM,R53_BAT_OFFSET_MV,rail);
done:
    RCC->AHB2RSTR1 |= RCC_AHB2RSTR1_ADC12RST;
    RCC->AHB2RSTR1 &= ~RCC_AHB2RSTR1_ADC12RST;
    RCC->AHB2ENR1 &= ~RCC_AHB2ENR1_ADC12EN;
    return mv;
}
