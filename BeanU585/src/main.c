#include "stm32u585xx.h"
#include "clock_plan.h"
#include "detector.h"
#include "spi_link.h"
#include "r53.h"
#include "recorder.h"
#include "power.h"
#include <string.h>

#define DMA_CH GPDMA1_Channel0
volatile uint32_t power_led_enabled=1; // Watch: 0 disables the steady power indication.
volatile unsigned battery_mv, battery_adc_errors, vdda_mv, vbus_present, charge_stat;
static volatile unsigned produced;
volatile uint32_t led_enabled = 1; // Set to 0 in Watch for current measurements.

// TIM1 is dedicated to D2. Use plain GPIO for startup, pairing and power-off.
static void green_write(unsigned duty)
{
    bool pwm=(RCC->APB2ENR & RCC_APB2ENR_TIM1EN)!=0;
    if (!duty || duty>=GREEN_PWM_TICKS) {
        GPIOA->BSRR=duty ? LED_PWR : LED_PWR<<16;
        if (pwm) {
            GPIOA->MODER=(GPIOA->MODER & ~GPIO_MODER_MODE8)|GPIO_MODER_MODE8_0;
            TIM1->CR1=0;
            RCC->APB2SMENR &= ~RCC_APB2SMENR_TIM1SMEN;
            RCC->APB2ENR &= ~RCC_APB2ENR_TIM1EN;
        }
        return;
    }
    if (pwm) {
        TIM1->CCR1=duty;
        return;
    }

    // PA8 AF1 = TIM1_CH1. 9 kHz running, 2.25 kHz with HPRE /4 in WFI.
    // Preload the compare value, no timer IRQ or extra CPU wakeups.
    RCC->APB2ENR |= RCC_APB2ENR_TIM1EN;
    (void)RCC->APB2ENR;
    RCC->APB2SMENR |= RCC_APB2SMENR_TIM1SMEN;
    TIM1->CR1=TIM_CR1_ARPE;
    TIM1->PSC=0;
    TIM1->ARR=GREEN_PWM_TICKS-1u;
    TIM1->CCMR1=TIM_CCMR1_OC1PE|TIM_CCMR1_OC1M_2|TIM_CCMR1_OC1M_1;
    TIM1->CCR1=duty;
    TIM1->EGR=TIM_EGR_UG;
    TIM1->CCER=TIM_CCER_CC1E;
    TIM1->BDTR=TIM_BDTR_MOE;
    TIM1->CR1 |= TIM_CR1_CEN;
    GPIOA->AFR[1]=(GPIOA->AFR[1] & ~GPIO_AFRH_AFSEL8)|GPIO_AFRH_AFSEL8_0;
    GPIOA->MODER=(GPIOA->MODER & ~GPIO_MODER_MODE8)|GPIO_MODER_MODE8_1;
}

static void led_write(bool active)
{
    GPIOA->BSRR=(active && led_enabled) ? LED_REC : LED_REC<<16;
    green_write(recorder_green_duty(produced,power_led_enabled!=0));
}

static void board_sample(uint32_t now)
{
    static uint32_t enabled_at;
    static bool sampling, sampled;
    vbus_present=!(GPIOC->IDR&VBUS_N);
    charge_stat=(GPIOB->IDR&CHG_MASK)>>12;
    power_inputs(now,vbus_present,charge_stat);
    if (!sampling && (!sampled || now-enabled_at>=50)) {
        GPIOC->BSRR=BAT_EN;
        enabled_at=now;
        sampling=true;
        return;
    }
    if (!sampling || now-enabled_at<5) return; // divider settles for >=80 ms
    unsigned rail;
    battery_mv=r53_battery_mv(&rail);
    vdda_mv=rail;
    GPIOC->BSRR=BAT_EN<<16;
    power_voltage(battery_mv);
    battery_adc_errors=bean_power.adc_errors;
    sampled=true;
    sampling=false;
}

// Six observations spaced 20 ms apart. This completes the initial divider
// settle and VBUS debounce before eMMC initialisation or U3 enable. SysTick
// has no IRQ here and is handed over to emmc.c after the last sample.
static void preflight(void)
{
    SysTick->LOAD=BEAN_SYSCLK_HZ/50u-1u;
    SysTick->VAL=0;
    SysTick->CTRL=SysTick_CTRL_CLKSOURCE_Msk|SysTick_CTRL_ENABLE_Msk;
    board_sample(0);
    for (unsigned i=1;i<=5;++i) {
        while (!(SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk)) {}
        board_sample(i);
    }
    SysTick->CTRL=0;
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

/* A watchdog reset normally preserves SRAM1, but releasing PWR_HOLD
 * during reset can still cause a cold boot on a battery-only board. */
__attribute__((section(".bss.retained"))) static volatile RestartLog restart_log;

static void power_off(bool manual)
{
    spi_link_release();
    GPIOC->BSRR=BAT_EN<<16;
    __disable_irq();
    GPIOA->BSRR=LED_REC<<16;
    green_write(0);
    // Storage has closed. SysTick is now free, even if eMMC never mounted.
    // Never delay a protective shutdown for the acknowledgement.
    if (manual && power_can_write() && !bean_power.low) {
        SysTick->LOAD=BEAN_SYSCLK_HZ/1000u*120u-1u;
        SysTick->VAL=0;
        SysTick->CTRL=SysTick_CTRL_CLKSOURCE_Msk|SysTick_CTRL_ENABLE_Msk;
        for (unsigned phase=0;phase<4;phase++) {
            GPIOA->BSRR=(phase&1u) ? LED_PWR : LED_PWR<<16;
            while (!(SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk)) {}
        }
        SysTick->CTRL=0;
    }
    GPIOA->BSRR=(LED_PWR|LED_REC|PWR_HOLD)<<16;
    __DSB();
    for (;;) __WFI();
}

static void watchdog_start(void)
{
    bean_health.reset_flags=RCC->CSR;
    RCC->CSR |= RCC_CSR_RMVF;
    if (!power_allow_start(&restart_log,(bean_health.reset_flags & RCC_CSR_IWDGRSTF)!=0,
                           (bean_health.reset_flags & RCC_CSR_BORRSTF)!=0)) {
        // Three failed starts. Do not repeatedly power-cycle storage or radio.
        fault=6;
        GPIOA->BSRR=(LED_PWR|PWR_HOLD)<<16;
        __DSB();
        for (;;) __WFI();
    }
    DBGMCU->APB1FZR1 |= DBGMCU_APB1FZR1_DBG_IWDG_STOP;
    IWDG->KR=0xcccc;
    IWDG->KR=0x5555;
    IWDG->PR=6;  // LSI /256, nominal 16 s including boot and storage stalls
    IWDG->RLR=1999;
    while (IWDG->SR & (IWDG_SR_PVU|IWDG_SR_RVU)) {}
    IWDG->KR=0xaaaa;
}

static void stop(uint32_t code)
{
    fault=restart_log.cause=code;
    __disable_irq();
    GPIOA->BSRR=LED_REC<<16;
    green_write(0);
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
    [2 ... 15+EXTI5_IRQn] = (uintptr_t)trap,
    [16+EXTI5_IRQn] = (uintptr_t)spi_link_irq,
    [17+EXTI5_IRQn ... 15+GPDMA1_Channel0_IRQn] = (uintptr_t)trap,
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
// ADF uses PLL1P upstream of HPRE. SPI is idle during WFI.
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
    r53_mic_pins();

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
    power_init();
    watchdog_start();
    clocks();
    preflight();
    if (!detector_init()) stop(1);
    bool mount_attempted=power_can_write();
    if (mount_attempted) recorder_mount();
    unsigned lost=0;
    bool radio=power_can_transfer();
    if (radio) spi_link_init();
    start_audio();
    unsigned last_sample=0;
    unsigned warmup = 6; // discard 120 ms at microphone startup
    for (;;) {
        __disable_irq();
        if (head==tail && !spi_link_pending() && !storage_scan) wait_for_event();
        __enable_irq();
        if (head==tail) {
            // DMA IRQ always has priority. Serve exactly one ready edge or
            // one blank-media read, then recheck the frame queue.
            if (spi_link_pending()) {
                spi_link_poll();
                led_write(recording && !recording_paused);
            } else if (storage_scan || storage_request==STORAGE_INIT_BLANK) {
                recorder_provision_step(!(GPIOC->IDR&VBUS_N));
            }
            continue;
        }
        unsigned total_lost=dropped_frames;
        if (lost!=total_lost) {
            recorder_overrun(total_lost-lost);
            lost=total_lost;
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
            uint32_t now=produced;
            if (last_sample!=now) {
                last_sample=now;
                board_sample(now+5u);
                if (power_should_stop()) {
                    if (radio) {
                        spi_link_release();
                        recorder_pair_clear();
                        radio=false;
                    }
                    if (recording && !recorder_shutdown()) restart_log.cause=7;
                    // VBUS may be present with an inhibited or failed charger.
                    // Only wait for cell recovery on a healthy charge path.
                    if (power_release_requested() && (GPIOA->IDR & KEY_N)) power_off(false);
                } else {
                    if (!mount_attempted && power_can_write()) {
                        mount_attempted=true;
                        recorder_mount();
                    }
                    if (!radio && power_can_transfer()) {
                        spi_link_init();
                        radio=true;
                    }
                }
                if (recorder_key(!(GPIOA->IDR & KEY_N))) power_off(true);
                recorder_service(now);
                bean_health.audio_lost=dropped_frames;
                bean_health.spi_errors=spi_errors;
            }
            if (normalize_adf_frame(queued[tail])) ++pcm_clip_frames;
            if (record_toggle && recording) detector_rearm();
            bool active=process_frame(queued[tail]);
            recorder_frame(queued[tail],level_db,active,vad_result==1);
        }
        __DMB();
        tail=(tail+1u)%QUEUE;
        // Reflect actual recording after detector, key and SPI handling.
        led_write(recording && !recording_paused);
        if (++frames==1500) restart_log.failures=0;
        // A busy SPI/IRQ loop alone must never keep the watchdog alive.
        IWDG->KR=0xaaaa;
        if (storage_request==STORAGE_INIT_BLANK && !storage_scan)
            recorder_provision_step(!(GPIOC->IDR&VBUS_N));
    }
}
