// Recorder R5.3 U2: sector-addressed eMMC user area, 3.3 V, four-bit SDR.
// Single aligned bounce buffer for FatFs (its buffers may be unaligned).
#include "stm32u585xx.h"
#include "clock_plan.h"
#include "ff.h"
#include "diskio.h"
#include <string.h>

#define HOST SDMMC1
#define RCA (2u<<16)
#define CMD_FLAGS (SDMMC_STA_CCRCFAIL|SDMMC_STA_CTIMEOUT|SDMMC_STA_CMDREND|SDMMC_STA_CMDSENT)
#define DATA_ERR (SDMMC_STA_DCRCFAIL|SDMMC_STA_DTIMEOUT|SDMMC_STA_TXUNDERR|SDMMC_STA_RXOVERR|SDMMC_STA_IDMATE|SDMMC_STA_DABORT)
#define DATA_FLAGS (DATA_ERR|SDMMC_STA_DATAEND|SDMMC_STA_DBCKEND|SDMMC_STA_BUSYD0END|SDMMC_STA_IDMABTC)
static DSTATUS state=STA_NOINIT;
static BYTE sector_buf[512] __attribute__((aligned(32)));
volatile uint32_t emmc_cmd,emmc_response,emmc_flags,emmc_sectors,emmc_stage;

// SysTick counts HCLK in thread mode. All individual timeouts are <455 ms.
static uint32_t ticks(uint32_t start) { return (start-SysTick->VAL)&0xffffffu; }
static void delay_ms(unsigned n)
{
    uint32_t start=SysTick->VAL;
    while (ticks(start)<n*(BEAN_SYSCLK_HZ/1000u)) {}
}

static int command(unsigned cmd,uint32_t arg)
{
    unsigned resp=cmd==0 ? 0 : (cmd==2 || cmd==9) ? SDMMC_CMD_WAITRESP:SDMMC_CMD_WAITRESP_0;
    unsigned data=cmd==8 || cmd==17 || cmd==24;
    emmc_cmd=cmd;
    HOST->ICR=CMD_FLAGS;
    HOST->ARG=arg;
    HOST->CMD=cmd|resp|SDMMC_CMD_CPSMEN|(data ? SDMMC_CMD_CMDTRANS:0);
    uint32_t start=SysTick->VAL;
    do {
        emmc_flags=HOST->STA;
        if (ticks(start)>BEAN_SYSCLK_HZ/20u) return 0;
    } while (!(emmc_flags & CMD_FLAGS) || (emmc_flags & SDMMC_STA_CPSMACT));
    emmc_response=HOST->RESP1;
    if (emmc_flags & SDMMC_STA_CTIMEOUT) return 0;
    if (!cmd) return (emmc_flags & SDMMC_STA_CMDSENT)!=0;
    if (cmd==1) return 1; // R3 has no CRC
    if (emmc_flags & SDMMC_STA_CCRCFAIL) return 0;
    if (resp==SDMMC_CMD_WAITRESP) return 1; // R2
    return (HOST->RESPCMD & 63u)==cmd && !(emmc_response & 0xfdffe088u);
}

static int ready(void)
{
    uint32_t start=SysTick->VAL;
    do {
        if (!(HOST->STA & SDMMC_STA_BUSYD0)) {
            if (!command(13,RCA)) return 0;
            if ((emmc_response&0x1f00u)==0x900u) return 1; // TRAN, ready for data
        }
    } while (ticks(start)<BEAN_SYSCLK_HZ/3u);
    return 0;
}

static int block(unsigned cmd,uint32_t arg)
{
    HOST->ICR=DATA_FLAGS;
    HOST->DTIMER=0xffffffu;
    HOST->DLEN=512;
    HOST->DCTRL=(9u<<SDMMC_DCTRL_DBLOCKSIZE_Pos)|(cmd==24 ? 0:SDMMC_DCTRL_DTDIR);
    HOST->IDMABASER=(uint32_t)sector_buf;
    __DMB();
    HOST->IDMACTRL=SDMMC_IDMA_IDMAEN;
    int ok=command(cmd,arg);
    if (ok) {
        uint32_t start=SysTick->VAL;
        do {
            emmc_flags=HOST->STA;
            if (ticks(start)>BEAN_SYSCLK_HZ/3u) { ok=0; break; }
        } while (!(emmc_flags&(DATA_ERR|SDMMC_STA_DATAEND)));
        if (emmc_flags&DATA_ERR) ok=0;
    }
    HOST->IDMACTRL=0;
    __DMB();
    HOST->DCTRL=0;
    return ok && (cmd!=24 || ready());
}

static void pins(void)
{
    RCC->AHB2ENR1 |= RCC_AHB2ENR1_GPIOCEN|RCC_AHB2ENR1_GPIODEN|RCC_AHB2ENR1_SDMMC1EN;
    (void)RCC->AHB2ENR1;
    RCC->CCIPR2 |= RCC_CCIPR2_SDMMCSEL; // PLL1P = 24.576 MHz
    RCC->AHB2RSTR1 |= RCC_AHB2RSTR1_SDMMC1RST;
    RCC->AHB2RSTR1 &= ~RCC_AHB2RSTR1_SDMMC1RST;
    GPIOC->BSRR=1u<<6; // EM_RSTn released, R7 pull-up
    GPIOC->OTYPER |= 1u<<6;
    GPIOC->AFR[1]=(GPIOC->AFR[1]&~0xfffffu)|0xcccccu;
    GPIOC->OSPEEDR |= 0x3ffu<<16;
    GPIOC->MODER=(GPIOC->MODER&~((3u<<12)|(0x3ffu<<16)))|(1u<<12)|(0x2aau<<16);
    GPIOD->AFR[0]=(GPIOD->AFR[0]&~(15u<<8))|(12u<<8);
    GPIOD->OSPEEDR |= 3u<<4;
    GPIOD->OTYPER |= 1u<<2;
    GPIOD->MODER=(GPIOD->MODER&~(3u<<4))|(2u<<4);
    SysTick->LOAD=0xffffffu;
    SysTick->VAL=0;
    SysTick->CTRL=SysTick_CTRL_CLKSOURCE_Msk|SysTick_CTRL_ENABLE_Msk;
}

DSTATUS disk_initialize(BYTE drive)
{
    if (drive) return STA_NOINIT;
    state=STA_NOINIT;
    emmc_sectors=0;
    emmc_stage=1;
    pins();
    HOST->CLKCR=32; // 384 kHz
    HOST->POWER=SDMMC_POWER_PWRCTRL;
    delay_ms(10);
    if (!command(0,0)) return state;
    delay_ms(2);
    emmc_stage=2;
    for (unsigned i=0;i<1200;i++) {
        if (!command(1,0x40ff8000u)) return state;
        if (emmc_response&0x80000000u) break;
        delay_ms(1);
    }
    if ((emmc_response&0xc0000000u)!=0xc0000000u) return state;
    emmc_stage=3;
    if (!command(2,0) || !command(3,RCA)) return state;
    GPIOD->OTYPER &= ~(1u<<2); // assigned RCA, CMD may now drive high
    if (!command(9,RCA) || !command(7,RCA) || !ready()) return state;
    emmc_stage=4;
    if (!block(8,0)) return state; // EXT_CSD SEC_COUNT, user partition only
    if ((sector_buf[179]&7u) || sector_buf[61]) return state;
    emmc_sectors=(uint32_t)sector_buf[212]|((uint32_t)sector_buf[213]<<8)|
        ((uint32_t)sector_buf[214]<<16)|((uint32_t)sector_buf[215]<<24);
    if (!emmc_sectors) return state;
    emmc_stage=5;
    if (!command(6,0x03b70100u) || !ready()) return state; // BUS_WIDTH=1 (4-bit SDR)
    HOST->CLKCR=SDMMC_CLKCR_WIDBUS_0|SDMMC_CLKCR_PWRSAV|2u; // 6.144 MHz
    if (!block(17,0)) return state;
    emmc_stage=6;
    state=0;
    return state;
}

DSTATUS disk_status(BYTE d) { return d ? STA_NOINIT:state; }

static DRESULT fail(void) { state=STA_NOINIT; return RES_ERROR; }

DRESULT disk_read(BYTE d,BYTE *p,LBA_t pos,UINT n)
{
    if (disk_status(d)) return RES_NOTRDY;
    if (!p || !n || pos>=emmc_sectors || n>emmc_sectors-pos) return RES_PARERR;
    while (n--) {
        if (!block(17,pos++)) return fail();
        memcpy(p,sector_buf,512);
        p+=512;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE d,const BYTE *p,LBA_t pos,UINT n)
{
    if (disk_status(d)) return RES_NOTRDY;
    if (!p || !n || pos>=emmc_sectors || n>emmc_sectors-pos) return RES_PARERR;
    while (n--) {
        memcpy(sector_buf,p,512);
        if (!block(24,pos++)) return fail();
        p+=512;
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE d,BYTE op,void *p)
{
    if (disk_status(d)) return RES_NOTRDY;
    if (op==CTRL_SYNC) return ready() ? RES_OK:fail();
    if (!p) return RES_PARERR;
    if (op==GET_SECTOR_COUNT) *(LBA_t *)p=emmc_sectors;
    else if (op==GET_SECTOR_SIZE) *(WORD *)p=512;
    else if (op==GET_BLOCK_SIZE) *(DWORD *)p=1;
    else return RES_PARERR;
    return RES_OK;
}
