#pragma once
#include "protocol.h"

extern unsigned threshold_db;
extern bool recording_paused;
bool recorder_key(bool pressed);
extern volatile unsigned sd_mounted, sd_error, recording, record_toggle, recorded_samples;
bool recorder_mount(void);
void recorder_overrun(void);
void recorder_frame(const int32_t *words, float level, bool active);
size_t recorder_request(uint8_t op, const uint8_t *data, size_t n, uint8_t *out);
