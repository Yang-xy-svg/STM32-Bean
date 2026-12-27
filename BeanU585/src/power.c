#include "power.h"
#include <stddef.h>

// U585 ADC1 uses the 14-bit VREFINT_CAL code acquired at 3 V. R32 = R33.
// Board trim is optional and independent of the factory reference calibration.
unsigned power_convert_mv(unsigned raw,unsigned ref,unsigned factory,
                          unsigned gain_ppm,int offset_mv,unsigned *vdda_mv)
{
    *vdda_mv=0;
    if (!raw || raw>=16383u || ref<4000 || ref>9000 ||
        factory<5000 || factory>8000 || gain_ppm<950000 || gain_ppm>1050000 ||
        offset_mv < -100 || offset_mv>100) return 0;
    unsigned rail=(factory*3000u+ref/2)/ref;
    if (rail<3000 || rail>3600) return 0;
    *vdda_mv=rail;
    unsigned mv=(raw*2u*rail+8191u)/16383u;
    int adjusted=(int)(((uint64_t)mv*gain_ppm+500000)/1000000)+offset_mv;
    return adjusted>0 ? (unsigned)adjusted:0;
}

/* Initial policy for the 4.2 V single-cell prototype, not a fuel gauge.
 * Validate with the actual cell and measured Vbat under radio / write load.
 * A software stop never replaces the pack protector or the charger NTC. */
enum { WARN_MV=3550, RELEASE_MV=3650, STOP_MV=3400, FULL_MV=4150 };
BeanPower bean_power;
BeanHealth bean_health;
static uint32_t last_frame;
static unsigned plug_run, status_run, charging_run, fault_run, full_run;
static unsigned low_run, recover_run, unsafe_run, usable_run;
static bool saw_charge;
static unsigned last_stat;

static unsigned count(bool condition, unsigned value, unsigned cap)
{
    return condition ? (value<cap ? value+1:cap):0;
}

void power_init(void)
{
    bean_power=(BeanPower){0};
    plug_run=status_run=charging_run=fault_run=full_run=0;
    low_run=recover_run=unsafe_run=usable_run=0;
    last_frame=UINT32_MAX;
    last_stat=4;
    saw_charge=false;
}

void power_inputs(uint32_t frame, bool external, unsigned stat)
{
    BeanPower *p=&bean_power;
    if (frame==last_frame) return; // draining a backlog is not elapsed time
    if (frame-last_frame!=1) plug_run=status_run=charging_run=fault_run=full_run=0;
    last_frame=frame;
    plug_run=count(external!=p->docked,plug_run,5);
    if (plug_run==5) {
        p->docked=external;
        ++p->dock_changes;
        p->charge=0;
        p->charger_fault=false;
        p->full_hint=false;
        plug_run=status_run=full_run=charging_run=fault_run=0;
        saw_charge=false;
    }
    p->external=external;
    p->raw_stat=stat&3u;
    if (!p->docked || !external) {
        charging_run=status_run=fault_run=full_run=0;
        saw_charge=p->full_hint=false;
        p->charge=0;
        return;
    }
    /* BQ25185 Table 6-2. PB12=STAT1 (bit 0), PB13=STAT2 (bit 1).
     * 01 is charging, 00/10 are faults. 11 also means sleep/disabled. */
    if (last_stat!=p->raw_stat) status_run=0;
    last_stat=p->raw_stat;
    status_run=count(true,status_run,25);
    charging_run=count(last_stat==1,charging_run,250);
    fault_run=count(!(last_stat&1),fault_run,5);
    if (last_stat!=3) { full_run=0; p->full_hint=false; }
    if (last_stat!=1) p->charge=0;
    if (fault_run>=5) {
        saw_charge=false;
        p->charge=0;
        p->charger_fault=true;
    }
    if (status_run>=25 && (last_stat&1)) {
        p->charger_fault=false;
        if (last_stat==1) p->charge=1;
    }
    if (charging_run==250) saw_charge=true;
}

static unsigned percentage(unsigned mv)
{
    static const uint16_t voltage[]={3300,3450,3550,3650,3750,3850,3950,4050,4150,4200};
    static const uint8_t soc[]={0,5,10,20,40,60,75,87,96,100};
    if (mv<=voltage[0]) return 0;
    for (size_t i=1;i<sizeof soc;i++) {
        if (mv<=voltage[i]) return soc[i-1]+
            (mv-voltage[i-1])*(soc[i]-soc[i-1])/(voltage[i]-voltage[i-1]);
    }
    return 100;
}

/* Called once per completed measurement, about once per second. */
void power_voltage(unsigned mv)
{
    BeanPower *p=&bean_power;
    p->sample_bad=mv<2000 || mv>4600;
    // Alternating conversion faults and real undervoltage must not keep
    // resetting two separate counters while an existing clip keeps growing.
    bool unsafe=p->sample_bad || mv<=STOP_MV;
    unsafe_run=count(unsafe,unsafe_run,3);
    usable_run=count(!unsafe,usable_run,3);
    if (p->sample_bad) {
        ++p->adc_errors;
        low_run=recover_run=full_run=0;
        p->full_hint=false;
        if (unsafe_run==3) {
            p->valid=false;
            p->adc_fault=true;
            p->mv=p->latest_mv=p->percent=0;
            saw_charge=false;
        }
        return;
    }
    if (usable_run==3) p->adc_fault=false;
    p->latest_mv=mv;
    p->mv=p->valid ? (3*p->mv+mv+2)/4:mv;
    p->valid=true;
    p->percent=percentage(p->mv);
    low_run=count(mv<=WARN_MV,low_run,3);
    recover_run=count(mv>=RELEASE_MV,recover_run,3);
    if (low_run==3) p->low=true;
    if (recover_run==3) p->critical=p->low=false;
    // Q4 reports voltage on the input, not which source feeds SYS.
    if (unsafe_run==3) p->critical=p->low=true;

    // Require charging history, a stable idle code and sustained high voltage.
    // Never infer "full" on initial connection from two high pins alone.
    full_run=count(p->docked && saw_charge && p->raw_stat==3 && status_run>=25 &&
                   mv>=FULL_MV && p->mv>=FULL_MV,full_run,15);
    // Hardware CE and TS are not routed to U1. Never report a definite
    // A4 'full' for the same high/high code as sleep or disabled charging.
    p->full_hint=full_run==15 && !p->charger_fault;
}

bool power_should_stop(void)
{
    return bean_power.critical || bean_power.adc_fault || bean_power.charger_fault;
}

bool power_can_write(void)
{
    const BeanPower *p=&bean_power;
    return p->valid && !p->sample_bad && p->latest_mv>STOP_MV && !power_should_stop()
        && p->external==p->docked && (!p->external || (p->raw_stat & 1u));
}

bool power_external_ready(void)
{
    return bean_power.external && bean_power.docked && power_can_write();
}

bool power_can_transfer(void)
{
    return power_can_write() && !bean_power.low && bean_power.latest_mv>WARN_MV;
}

bool power_release_requested(void)
{
    const BeanPower *p=&bean_power;
    // A failed sensor does not prove the battery is empty. On stable VBUS,
    // keep SWD and the ADC retry path alive with storage and U3 disabled.
    // Actual low voltage overrides this exception unless charging is active.
    if (p->critical)
        return !p->external || !p->docked || p->charger_fault || p->raw_stat!=1;
    return p->adc_fault && (!p->external || !p->docked || p->charger_fault);
}

volatile unsigned previous_fault, watchdog_boots;

bool power_allow_start(volatile RestartLog *log, bool watchdog, bool brownout)
{
    const uint32_t tag=0x52353357u;
    previous_fault=0;
    if (!watchdog || brownout || log->tag!=tag || log->failures>3) {
        *log=(RestartLog){.tag=tag};
    } else {
        previous_fault=log->cause;
        if (log->failures<3) ++log->failures;
    }
    watchdog_boots=log->failures;
    log->cause=0;
    return watchdog_boots<3;
}
