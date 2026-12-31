#pragma once
#include "protocol.h"

extern unsigned threshold_db;
extern bool recording_paused;
bool recorder_key(bool pressed);
bool recorder_pair_light(uint32_t frame, bool normal);
void recorder_pair_clear(void);
enum { GREEN_PWM_TICKS=4096 };
unsigned recorder_green_duty(uint32_t frame, bool steady);
extern volatile unsigned sd_mounted, sd_error, recording, record_toggle, recorded_samples;
bool recorder_mount(void);
void recorder_overrun(uint32_t dropped);
// speech is the filtered VAD result for this frame, not the open gate.
void recorder_frame(const int32_t *words, float level, bool active, bool speech);
extern volatile unsigned voice_discarded;
size_t recorder_request(uint8_t op, const uint8_t *data, size_t n, uint8_t *out);

/* No radio or boot code sets this maintenance latch. */
#define STORAGE_INIT_BLANK 0x4245414Eu
extern volatile uint32_t storage_request, storage_sector, storage_sectors;
extern volatile unsigned storage_scan, storage_result;
extern volatile unsigned storage_retries, storage_recovered, storage_skipped;
extern volatile unsigned storage_last_error, recording_segments;
void recorder_service(uint32_t frame);
void recorder_provision_step(bool external);
bool recorder_shutdown(void);
extern volatile unsigned event_overflow;
