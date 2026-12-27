#include "stm32u585xx.h"
#include "spi_link.h"
#include "recorder.h"
#include <string.h>

#define CS (1u<<4)
#define RDY (1u<<5)
static uint8_t tx[BEAN_SLOT],rx[BEAN_SLOT];
volatile unsigned spi_errors,spi_requests;

static void configure(void)
{
    RCC->APB2RSTR |= RCC_APB2RSTR_SPI1RST;
    RCC->APB2RSTR &= ~RCC_APB2RSTR_SPI1RST;
    SPI1->CR1=SPI_CR1_SSI;
    SPI1->CFG1=(3u<<SPI_CFG1_MBR_Pos)|7u; // PCLK2 /16 = 2.304 MHz
    SPI1->CFG2=SPI_CFG2_MASTER|SPI_CFG2_SSM|SPI_CFG2_AFCNTR|SPI_CFG2_CPHA;
    SPI1->CR1|=SPI_CR1_SPE;
    SPI1->CR1|=SPI_CR1_CSTART;
}

void spi_link_init(void)
{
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
    GPIOC->BSRR=1u<<4; // enable U3 after CS is inactive
}

void spi_link_release(void)
{
    GPIOA->MODER |= 0xff00u;
    RCC->APB2ENR &= ~RCC_APB2ENR_SPI1EN;
    GPIOC->BSRR=1u<<20;
}

void spi_link_poll(void)
{
    // Poll once per 20 ms audio frame. C3 holds RDY high until CS rises.
    // First slot carries the request, second clocks the response out.
    if (!(GPIOC->IDR & RDY)) return;
    GPIOA->BSRR=CS<<16;
    for (unsigned i=0;i<BEAN_SLOT;i++) {
        unsigned t=10000;
        while (!(SPI1->SR & SPI_SR_TXP)) if (!--t) goto error;
        *(volatile uint8_t *)&SPI1->TXDR=tx[i];
        t=10000;
        while (!(SPI1->SR & SPI_SR_RXP)) if (!--t) goto error;
        rx[i]=*(volatile uint8_t *)&SPI1->RXDR;
    }
    GPIOA->BSRR=CS;
    memset(tx,0,sizeof tx);
    if (valid_slot(rx,false)) {
        ++spi_requests;
        size_t n=recorder_request(rx[2],rx+HEADER_SIZE,data_size(rx),tx+HEADER_SIZE);
        if (n) seal(tx,rx[2]|BEAN_REPLY,rx[3],n);
    } else if (rx[0]) ++spi_errors;
    return;
error:
    GPIOA->BSRR=CS;
    ++spi_errors;
    memset(tx,0,sizeof tx);
    configure();
}
