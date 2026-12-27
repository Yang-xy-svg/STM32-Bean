#include "stm32u585xx.h"
#include "spi_link.h"
#include "clock_plan.h"
#include "recorder.h"
#include <string.h>

#define CS (1u<<4)
#define RDY (1u<<5)
static uint8_t tx[BEAN_SLOT],rx[BEAN_SLOT];
volatile unsigned spi_errors,spi_requests,spi_slow;
static volatile bool ready_edge;

/* Do not start a second transaction just because RDY is still high when CS
 * rises. The C3 GPIO callback takes time. Each slot needs a fresh edge. */
void spi_link_irq(void)
{
    EXTI->RPR1=RDY;
    ready_edge=true;
    __DSB();
}

bool spi_link_pending(void)
{
    return ready_edge;
}

static void configure(void)
{
    RCC->APB2RSTR |= RCC_APB2RSTR_SPI1RST;
    RCC->APB2RSTR &= ~RCC_APB2RSTR_SPI1RST;
    SPI1->CR1=SPI_CR1_SSI;
    // PCLK2 /8 = 4.608 MHz. Fall back to the R5.3 /16 rate on link errors.
    SPI1->CFG1=((spi_slow ? BEAN_SPI_MBR_SAFE:BEAN_SPI_MBR)<<SPI_CFG1_MBR_Pos)|7u;
    SPI1->CFG2=SPI_CFG2_MASTER|SPI_CFG2_SSM|SPI_CFG2_AFCNTR|SPI_CFG2_CPHA;
    SPI1->CR1|=SPI_CR1_SPE;
    SPI1->CR1|=SPI_CR1_CSTART;
}

void spi_link_init(void)
{
    ready_edge=false;
    memset(tx,0,sizeof tx);
    RCC->CCIPR1 &= ~RCC_CCIPR1_SPI1SEL;
    RCC->APB2ENR |= RCC_APB2ENR_SPI1EN;
    (void)RCC->APB2ENR;
    GPIOA->BSRR=CS;
    GPIOA->AFR[0]=(GPIOA->AFR[0]&0x000fffffu)|0x55500000u;
    GPIOA->OSPEEDR=(GPIOA->OSPEEDR&~0xff00u)|0xaa00u;
    GPIOA->PUPDR &= ~0xff00u;
    configure();
    // PA4 software CS, PA5 SCK, PA6 MISO, PA7 MOSI.
    GPIOA->MODER=(GPIOA->MODER&~0xff00u)|0xa900u;
    GPIOC->PUPDR=(GPIOC->PUPDR&~(3u<<10))|(2u<<10);
    GPIOC->MODER &= ~(3u<<10);
    EXTI->EXTICR[1]=(EXTI->EXTICR[1]&~EXTI_EXTICR2_EXTI5)|EXTI_EXTICR2_EXTI5_1;
    EXTI->FTSR1 &= ~RDY;
    EXTI->RTSR1 |= RDY;
    EXTI->RPR1=RDY;
    NVIC_ClearPendingIRQ(EXTI5_IRQn);
    NVIC_SetPriority(EXTI5_IRQn,3); // audio DMA retains priority 0
    EXTI->IMR1 |= RDY;
    NVIC_EnableIRQ(EXTI5_IRQn);
    GPIOC->BSRR=1u<<4; // enable U3 after CS is inactive
}

void spi_link_release(void)
{
    EXTI->IMR1 &= ~RDY;
    NVIC_DisableIRQ(EXTI5_IRQn);
    ready_edge=false;
    memset(tx,0,sizeof tx);
    memset(rx,0,sizeof rx);
    GPIOA->MODER |= 0xff00u;
    RCC->APB2ENR &= ~RCC_APB2ENR_SPI1EN;
    GPIOC->BSRR=1u<<20;
}

void spi_link_poll(void)
{
    // Latch consumption, RDY validation and CS assertion are one operation.
    // Only transfer once even if a withdrawn edge is followed by a new slot
    // before the delayed ISR gets a chance to run.
    __disable_irq();
    if (!ready_edge) { __enable_irq(); return; }
    ready_edge=false;
    if (!(GPIOC->IDR & RDY)) { __enable_irq(); return; }
    GPIOA->BSRR=CS<<16;
    EXTI->RPR1=RDY;
    __DSB();
    NVIC_ClearPendingIRQ(EXTI5_IRQn);
    __enable_irq();

    // Bounded four-byte pipeline. An interrupted loop cannot overrun RX.
    unsigned sent=0, received=0, budget=10000;
    while (received<BEAN_SLOT) {
        uint32_t sr=SPI1->SR;
        if (sr & (SPI_SR_OVR|SPI_SR_MODF)) goto error;
        if (sr & SPI_SR_RXP) {
            rx[received++]=*(volatile uint8_t *)&SPI1->RXDR;
            budget=10000;
        }
        if (sent<BEAN_SLOT && sent-received<4 && (sr & SPI_SR_TXP))
            *(volatile uint8_t *)&SPI1->TXDR=tx[sent++];
        if (!--budget) goto error;
    }
    GPIOA->BSRR=CS;
    memset(tx,0,sizeof tx);
    if (valid_slot(rx,false)) {
        ++spi_requests;
        size_t n=recorder_request(rx[2],rx+HEADER_SIZE,data_size(rx),tx+HEADER_SIZE);
        if (n) seal(tx,rx[2]|BEAN_REPLY,rx[3],n);
    } else if (rx[0]) goto error;
    return;
error:
    GPIOA->BSRR=CS;
    ++spi_errors;
    spi_slow=1;
    memset(tx,0,sizeof tx);
    configure();
}
