#pragma once
#include <stdbool.h>
#include <stdint.h>

/* The R5.3 dock has two supply contacts. "docked" means debounced VBUS,
 * not detection of a specific cradle. All times are 20 ms producer ticks. */
typedef struct {
    uint32_t dock_changes, adc_errors;
    unsigned mv, latest_mv, percent, raw_stat, charge;
    bool full_hint, adc_fault, external, sample_bad;
    bool valid, docked, low, critical, charger_fault;
} BeanPower;

typedef struct {
    uint32_t reset_flags, audio_lost, spi_errors;
} BeanHealth;

extern BeanPower bean_power;
extern BeanHealth bean_health;
void power_init(void);
void power_inputs(uint32_t frame, bool external, unsigned stat);
void power_voltage(unsigned mv);
// New writes are gated immediately. An existing clip gets one final save
// only on sustained loss of power quality.
bool power_can_write(void);
bool power_should_stop(void);
bool power_release_requested(void);
bool power_can_transfer(void);
bool power_external_ready(void);
unsigned power_convert_mv(unsigned raw, unsigned ref, unsigned factory,
                          unsigned gain_ppm, int offset_mv, unsigned *vdda_mv);

/* This small block is excluded from scatter loading. It is trustworthy only
 * on a watchdog reset with the expected tag and a sane failure counter. */
typedef struct { uint32_t tag, failures, cause; } RestartLog;
extern volatile unsigned previous_fault, watchdog_boots;
bool power_allow_start(volatile RestartLog *log, bool watchdog, bool brownout);
