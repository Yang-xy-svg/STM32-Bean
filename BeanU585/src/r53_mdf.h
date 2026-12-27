#pragma once
#include "stm32u585xx.h"
#include <string.h>

// PB1 MDF1_SDI0 and PB2 MDF1_CKI0 see the same microphone and the PB3 clock.
// Keep ADF running throughout. During MDF startup and on loss of CKI, the
// already sampled ADF frame is still valid. Only one channel ever drives CLK.
#define REC_DMA GPDMA1_Channel1
static int32_t mdf_ring[2*SAMPLES];
static uint32_t mdf_node[3] __attribute__((aligned(16)));
static volatile unsigned mdf_running;
static unsigned mdf_cursor,mdf_sync;
volatile unsigned mdf_frames,mdf_fallbacks,mdf_fault;

static void mdf_record(bool on)
{
    if (mdf_running==on || mdf_fault) return;
    if (!on) {
        mdf_running=0;
        __DMB();
        REC_DMA->CCR |= DMA_CCR_SUSP;
        if (!r53_wait(&REC_DMA->CSR,DMA_CSR_SUSPF,true)) { mdf_fault=1; return; }
        REC_DMA->CCR=DMA_CCR_RESET;
        RCC->AHB1RSTR |= RCC_AHB1RSTR_MDF1RST;
        RCC->AHB1RSTR &= ~RCC_AHB1RSTR_MDF1RST;
        RCC->AHB1ENR &= ~RCC_AHB1ENR_MDF1EN;
        GPIOB->MODER |= 15u<<2;
        return;
    }
    RCC->CCIPR2=(RCC->CCIPR2&~RCC_CCIPR2_MDF1SEL)|RCC_CCIPR2_MDF1SEL_0;
    RCC->AHB1ENR |= RCC_AHB1ENR_MDF1EN;
    (void)RCC->AHB1ENR;
    RCC->AHB1SMENR |= RCC_AHB1SMENR_MDF1SMEN;
    GPIOB->AFR[0]=(GPIOB->AFR[0]&~0xff0u)|0x660u;
    GPIOB->PUPDR &= ~(15u<<2);
    GPIOB->MODER=(GPIOB->MODER&~(15u<<2))|(10u<<2);
    MDF1->CKGCR=MDF_CKGCR_CKDEN;
    MDF_Filter_TypeDef *f=MDF1_Filter0;
    f->SITFCR=MDF_SITFCR_SCKSRC_1|MDF_SITFCR_SITFMOD_0|(16u<<MDF_SITFCR_STH_Pos);
    f->SITFCR |= MDF_SITFCR_SITFEN;
    f->BSMXCR=0;
    f->DFLTCICR=ADF1_Filter0->DFLTCICR;
    f->DFLTRSFR=0;
    f->DFLTCR=MDF_DFLTCR_DMAEN;
    uint32_t addr=(uint32_t)mdf_node;
    mdf_node[0]=sizeof mdf_ring;
    mdf_node[1]=(uint32_t)mdf_ring;
    mdf_node[2]=DMA_CLLR_UB1|DMA_CLLR_UDA|DMA_CLLR_ULL|(addr&DMA_CLLR_LA);
    REC_DMA->CFCR=DMA_CSR_HTF|DMA_CSR_TCF|DMA_CSR_SUSPF|ERR_FLAGS;
    REC_DMA->CLBAR=addr&0xffff0000u;
    REC_DMA->CTR1=DMA_CTR1_SDW_LOG2_1|DMA_CTR1_DDW_LOG2_1|DMA_CTR1_DINC;
    REC_DMA->CTR2=92u;
    REC_DMA->CBR1=sizeof mdf_ring;
    REC_DMA->CSAR=(uint32_t)&f->DFLTDR;
    REC_DMA->CDAR=(uint32_t)mdf_ring;
    REC_DMA->CLLR=mdf_node[2];
    mdf_sync=0;
    __DMB();
    REC_DMA->CCR=DMA_CCR_EN;
    f->DFLTCR |= MDF_DFLTCR_DFLTEN;
    mdf_running=1;
}

// The clocks are physically tied. Advance by exactly one frame each time,
// regardless of interrupt jitter. Leave 16 samples between the copy and DMA.
static bool mdf_copy(int32_t *dest)
{
    if (!mdf_running) return false;
    if ((REC_DMA->CSR&ERR_FLAGS) ||
        (MDF1_Filter0->DFLTISR&(MDF_DFLTISR_DOVRF|MDF_DFLTISR_RFOVRF|MDF_DFLTISR_CKABF))) {
        MDF1_Filter0->DFLTISR=MDF_DFLTISR_CKABF|MDF_DFLTISR_DOVRF|MDF_DFLTISR_RFOVRF;
        mdf_sync=0;
        ++mdf_fallbacks;
        return false;
    }
    unsigned end=2*SAMPLES-(REC_DMA->CBR1&DMA_CBR1_BNDT)/4;
    if (mdf_sync<2) {
        ++mdf_sync;
        mdf_cursor=(end+2*SAMPLES-16)%(2*SAMPLES);
        return false;
    }
    unsigned available=(end+2*SAMPLES-mdf_cursor)%(2*SAMPLES);
    if (available<SAMPLES || available>SAMPLES+64) {
        ++mdf_fallbacks;
        mdf_sync=0;
        return false;
    }
    unsigned first=2*SAMPLES-mdf_cursor;
    if (first>SAMPLES) first=SAMPLES;
    __DMB();
    memcpy(dest,mdf_ring+mdf_cursor,first*sizeof *dest);
    if (first<SAMPLES) memcpy(dest+first,mdf_ring,(SAMPLES-first)*sizeof *dest);
    mdf_cursor=(mdf_cursor+SAMPLES)%(2*SAMPLES);
    ++mdf_frames;
    return true;
}
