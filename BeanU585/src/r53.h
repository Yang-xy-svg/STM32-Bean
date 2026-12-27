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

// PC0 ADC1_IN1. Nominal 3.3 V VDDA, 100k/100k divider. No SOC inference.
static inline unsigned r53_battery_mv(void)
{
    unsigned mv=0;
    PWR->SVMCR |= PWR_SVMCR_ASV;
    RCC->CCIPR3=(RCC->CCIPR3&~RCC_CCIPR3_ADCDACSEL)|RCC_CCIPR3_ADCDACSEL_2;
    RCC->AHB2ENR1 |= RCC_AHB2ENR1_ADC12EN;
    (void)RCC->AHB2ENR1;
    RCC->AHB2RSTR1 |= RCC_AHB2RSTR1_ADC12RST;
    RCC->AHB2RSTR1 &= ~RCC_AHB2RSTR1_ADC12RST;
    ADC12_COMMON->CCR=ADC_CCR_PRESC_0;
    ADC1->CR=ADC_CR_ADVREGEN;
    if (!r53_wait(&ADC1->ISR,ADC_ISR_LDORDY,true)) goto done;
    ADC1->CR |= ADC_CR_ADCAL;
    if (!r53_wait(&ADC1->CR,ADC_CR_ADCAL,false)) goto done;
    ADC1->PCSEL=ADC_PCSEL_PCSEL_1;
    ADC1->SQR1=ADC_SQR1_SQ1_0;
    ADC1->SMPR1=ADC_SMPR1_SMP1;
    ADC1->CR |= ADC_CR_ADEN;
    if (!r53_wait(&ADC1->ISR,ADC_ISR_ADRDY,true)) goto done;
    ADC1->CR |= ADC_CR_ADSTART;
    if (r53_wait(&ADC1->ISR,ADC_ISR_EOC,true))
        mv=(ADC1->DR*6600u+8191u)/16383u;
done:
    RCC->AHB2RSTR1 |= RCC_AHB2RSTR1_ADC12RST;
    RCC->AHB2RSTR1 &= ~RCC_AHB2RSTR1_ADC12RST;
    RCC->AHB2ENR1 &= ~RCC_AHB2ENR1_ADC12EN;
    return mv;
}
