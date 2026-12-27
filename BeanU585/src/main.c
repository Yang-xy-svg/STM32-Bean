#include "stm32u585xx.h"
#include "clock_plan.h"
#include "detector.h"
#include "spi_link.h"
#include "r53.h"
#include "recorder.h"
#include <string.h>

#define DMA_CH GPDMA1_Channel0
volatile uint32_t power_led_enabled; // off by default
volatile unsigned battery_mv, battery_adc_errors, vbus_present, charge_stat;
static volatile unsigned produced;
volatile uint32_t led_enabled = 1; // Set to 0 in Watch for current measurements.

static void led_write(bool active)
{
    GPIOA->BSRR = ((active && led_enabled) ? LED_REC : LED_REC<<16) |
        (power_led_enabled ? LED_PWR : LED_PWR<<16);
}

static void board_sample(void)
{
    static unsigned phase,enabled_at;
    vbus_present=!(GPIOC->IDR&VBUS_N);
    charge_stat=(GPIOB->IDR&CHG_MASK)>>12;
    if (!phase) {
        GPIOC->BSRR=BAT_EN;
        enabled_at=produced;
    }
    // DMA production time, independent of how quickly queued frames drain.
    if (phase==5 && produced-enabled_at<4) return;
    if (phase==5) {
        battery_mv=r53_battery_mv();
        if (!battery_mv) ++battery_adc_errors;
        GPIOC->BSRR=BAT_EN<<16;
    }
    if (++phase>=1500) phase=0;
}

#define ERR_FLAGS (DMA_CSR_DTEF | DMA_CSR_ULEF | DMA_CSR_USEF | DMA_CSR_TOF)
#include "r53_mdf.h"

static int32_t audio[2][SAMPLES];
static uint32_t reload[3] __attribute__((aligned(16)));
volatile uint32_t frames, fault;
// A slow card must never hold a DMA half-buffer while it is reused.
// One producer (DMA IRQ), one consumer (main). 23 usable slots (460 ms) in SRAM1.
enum { QUEUE = 24 };
static int32_t queued[QUEUE][SAMPLES];
static volatile unsigned head, tail;
volatile unsigned dropped_frames, queue_peak;

extern void __main(void);
void Reset_Handler(void)
{
    r53_hold();
    SCB->CPACR |= 0xFu << 20;
    __DSB();
    __ISB();
    SCB->VTOR = 0x08000000u;
    __main();
}

static void stop(uint32_t code)
{
    fault = code;
    led_write(false);
    __disable_irq();
    for (;;) __WFI();
}

static void trap(void) { stop(0x10000u | __get_IPSR()); }

static void dma_irq(void)
{
    uint32_t flags = DMA_CH->CSR & (ERR_FLAGS | DMA_CSR_HTF | DMA_CSR_TCF);
    DMA_CH->CFCR = flags;
    if (flags & ERR_FLAGS) stop(flags);
    if (flags != ((produced & 1u) ? DMA_CSR_TCF : DMA_CSR_HTF)) stop(4);
    unsigned next=(head+1u)%QUEUE;
    if (next==tail) ++dropped_frames;
    else {
        __DMB();
        if (!mdf_copy(queued[head]))
            memcpy(queued[head],audio[produced&1u],sizeof audio[0]);
        __DMB();
        head=next;
        unsigned depth=(next+QUEUE-tail)%QUEUE;
        if (depth>queue_peak) queue_peak=depth;
    }
    ++produced;
}

__attribute__((used,section("RESET")))
const uintptr_t vectors[16+128] = {
    [0] = 0x20030000u,
    [1] = (uintptr_t)Reset_Handler,
    [2 ... 15+GPDMA1_Channel0_IRQn] = (uintptr_t)trap,
    [16+GPDMA1_Channel0_IRQn] = (uintptr_t)dma_irq,
    [17+GPDMA1_Channel0_IRQn ... 143] = (uintptr_t)trap
};

static void clocks(void)
{
    RCC->AHB3ENR |= RCC_AHB3ENR_PWREN;
    (void)RCC->AHB3ENR;
    PWR->VOSR = (PWR->VOSR & ~PWR_VOSR_VOS) | PWR_VOSR_VOS_0; // Range 3
    while (!(PWR->VOSR & PWR_VOSR_VOSRDY)) {}
    // ES0499: leave Flash prefetch off on low-power entry. DMA uses SRAM only.
    FLASH->ACR = (FLASH->ACR & ~(FLASH_ACR_LATENCY | FLASH_ACR_PRFTEN))
               | FLASH_ACR_LATENCY_3WS | FLASH_ACR_SLEEP_PD;
    while ((FLASH->ACR & FLASH_ACR_LATENCY) != FLASH_ACR_LATENCY_3WS) {}
    ICACHE->CR |= ICACHE_CR_EN;
    RCC->CR |= RCC_CR_HSION;
    while (!(RCC->CR & RCC_CR_HSIRDY)) {}
    // HSI16 /3 * (27 + 5308/8192) ~= 147.456 MHz. PLL input in 4-8 MHz range.
    RCC->PLL1CFGR = RCC_PLL1CFGR_PLL1SRC_1 | ((BEAN_PLL_M-1u) << RCC_PLL1CFGR_PLL1M_Pos)
                  | RCC_PLL1CFGR_PLL1PEN | RCC_PLL1CFGR_PLL1REN;
    RCC->PLL1DIVR = (BEAN_PLL_N-1u) | ((BEAN_PLL_P-1u) << RCC_PLL1DIVR_PLL1P_Pos)
                  | (1u << RCC_PLL1DIVR_PLL1Q_Pos) | ((BEAN_PLL_R-1u) << RCC_PLL1DIVR_PLL1R_Pos);
    RCC->PLL1FRACR = BEAN_PLL_FRAC << RCC_PLL1FRACR_PLL1FRACN_Pos;
    RCC->PLL1CFGR |= RCC_PLL1CFGR_PLL1FRACEN;
    RCC->CR |= RCC_CR_PLL1ON;
    while (!(RCC->CR & RCC_CR_PLL1RDY)) {}
    RCC->CFGR1 |= RCC_CFGR1_SW;
    while ((RCC->CFGR1 & RCC_CFGR1_SWS) != RCC_CFGR1_SWS) {}
    RCC->CR &= ~RCC_CR_MSISON; // startup clock is no longer a consumer
    RCC->CCIPR3 = (RCC->CCIPR3 & ~RCC_CCIPR3_ADF1SEL) | RCC_CCIPR3_ADF1SEL_0;
    // All linked objects, the DMA list, heap and stack fit in SRAM1.
    RCC->AHB2SMENR1 &= ~(RCC_AHB2SMENR1_SRAM2SMEN | RCC_AHB2SMENR1_SRAM3SMEN);
    RCC->AHB3SMENR &= ~RCC_AHB3SMENR_SRAM4SMEN;
}

// Called with IRQs masked. A pending IRQ wakes WFI, then runs at full speed.
// Both PDM filters use PLL1P upstream of HPRE. SPI is idle during WFI.
static void wait_for_event(void)
{
    const uint32_t run = RCC->CFGR2;
    RCC->CFGR2 = (run & ~RCC_CFGR2_HPRE) | RCC_CFGR2_HPRE_3 | RCC_CFGR2_HPRE_0;
    (void)RCC->CFGR2;
    __DSB();
    __WFI();
    RCC->CFGR2 = run;
    (void)RCC->CFGR2;
    __DSB();
    __ISB();
}

volatile unsigned adf_saturations, pcm_clip_frames;
_Static_assert(BEAN_PCM_HZ * FRAME_MS == SAMPLES * 1000, "DMA frame size");

static void start_audio(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPDMA1EN;
    RCC->AHB3ENR |= RCC_AHB3ENR_ADF1EN;
    (void)RCC->AHB3ENR;
    RCC->AHB3SMENR |= RCC_AHB3SMENR_ADF1SMEN;
    // PB3 = ADF1_CCK0, PB4 = ADF1_SDI0. Use SWD without SWO/JTAG.
    GPIOB->AFR[0] = (GPIOB->AFR[0] & ~(0xffu << 12)) | (0x33u << 12);
    GPIOB->PUPDR &= ~(0xfu << 6);
    GPIOB->OSPEEDR = (GPIOB->OSPEEDR & ~(3u << 6)) | (2u << 6);
    GPIOB->MODER = (GPIOB->MODER & ~(0xfu << 6)) | (0xau << 6);

    // PLL1P / 1 / 8 = 3.072 MHz. LR grounded: mic drives on falling,
    // sample stream 0 on rising. Normal SPI mode uses the internal CCK0.
    MDF_Filter_TypeDef *f = ADF1_Filter0;
    ADF1->CKGCR = ((BEAN_CCK_DIV-1u) << MDF_CKGCR_CCKDIV_Pos)
                 | MDF_CKGCR_CCK0DIR | MDF_CKGCR_CCK0EN;
    ADF1->CKGCR |= MDF_CKGCR_CKDEN;
    // Normal SPI requires STH >= 4. Allow two complete CCK periods and
    // clear the startup clock-absent flag once the first edges have arrived.
    f->SITFCR = MDF_SITFCR_SITFMOD_0 | (16u << MDF_SITFCR_STH_Pos);
    f->SITFCR |= MDF_SITFCR_SITFEN;
    for (unsigned n=0; ; ++n) {
        f->DFLTISR = MDF_DFLTISR_CKABF;
        if (!(f->DFLTISR & MDF_DFLTISR_CKABF)) break;
        if (n==10000) stop(5);
    }
    f->BSMXCR = 0;
    // Sinc5 /16, scale +3.5 dB, reshape /4, 30 Hz high pass.
    f->DFLTCICR = (5u << MDF_DFLTCICR_CICMOD_Pos)
                | ((BEAN_CIC_DIV-1u) << MDF_DFLTCICR_MCICD_Pos)
                | (1u << MDF_DFLTCICR_SCALE_Pos);
    f->DFLTRSFR = 0;
    f->DFLTCR = MDF_DFLTCR_DMAEN;

    // Compact self-linked GPDMA node: restore byte count, destination and link.
    uint32_t addr = (uint32_t)reload;
    reload[0] = sizeof audio;
    reload[1] = (uint32_t)audio;
    reload[2] = DMA_CLLR_UB1 | DMA_CLLR_UDA | DMA_CLLR_ULL | (addr & DMA_CLLR_LA);
    DMA_CH->CLBAR = addr & 0xffff0000u;
    DMA_CH->CTR1 = DMA_CTR1_SDW_LOG2_1 | DMA_CTR1_DDW_LOG2_1 | DMA_CTR1_DINC;
    DMA_CH->CTR2 = 98u; // GPDMA1_REQUEST_ADF1_FLT0
    DMA_CH->CBR1 = reload[0];
    DMA_CH->CSAR = (uint32_t)&f->DFLTDR;
    DMA_CH->CDAR = reload[1];
    DMA_CH->CLLR = reload[2];
    NVIC_EnableIRQ(GPDMA1_Channel0_IRQn);
    __DMB();
    DMA_CH->CCR = DMA_CCR_HTIE | DMA_CCR_TCIE | DMA_CCR_DTEIE | DMA_CCR_ULEIE
                | DMA_CCR_USEIE | DMA_CCR_EN;
    f->DFLTCR |= MDF_DFLTCR_DFLTEN;
}

int main(void)
{
    r53_gpio();
    led_write(false);
    clocks();
    if (!detector_init()) stop(1);
    recorder_mount(); // keep detection available even without a filesystem
    unsigned lost=0;
    spi_link_init();
    start_audio();
    unsigned warmup = 6; // discard 120 ms at microphone startup
    for (;;) {
        __disable_irq();
        if (head == tail) wait_for_event();
        __enable_irq();
        if (head == tail) continue;
        if (lost!=dropped_frames) {
            lost=dropped_frames;
            recorder_overrun();
        }
        uint32_t flags=ADF1_Filter0->DFLTISR;
        if (flags & (MDF_DFLTISR_DOVRF | MDF_DFLTISR_RFOVRF)) stop(3);
        if (flags & MDF_DFLTISR_SATF) {
            ADF1_Filter0->DFLTISR=MDF_DFLTISR_SATF;
            if (!warmup) ++adf_saturations;
        }
        __DMB();
        if (warmup) --warmup;
        else {
            board_sample();
            if (recorder_key(!(GPIOA->IDR & KEY_N))) {
                spi_link_release();
                GPIOC->BSRR=BAT_EN<<16;
                GPIOA->BSRR=(LED_PWR|LED_REC|PWR_HOLD)<<16;
                __DSB();
                __disable_irq();
                for (;;) __WFI();
            }
            if (normalize_adf_frame(queued[tail])) ++pcm_clip_frames;
            bool active=process_frame(queued[tail]);
            recorder_frame(queued[tail],level_db,active);
        }
        __DMB();
        tail=(tail+1u)%QUEUE;
        spi_link_poll();
        mdf_record(recording && !recording_paused);
        // Reflect actual recording after detector, key and SPI handling.
        led_write(recording && !recording_paused);
        ++frames;
    }
}
