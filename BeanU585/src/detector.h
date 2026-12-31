#pragma once
#include <stdbool.h>
#include <stdint.h>

#define FRAME_MS 20u
#define SAMPLES 960u
extern unsigned threshold_db;
extern unsigned voice_window_seconds;
#define THRESHOLD_DB ((float)threshold_db)
#define CAL_OFFSET_DB 0.0f
#define VAD_GAIN 4
#define VAD_MODE 2
#define TIMEOUT_MS 5000u

typedef struct {
    bool active, inhibited, confirmed;
    unsigned no_voice_ms, quiet_ms;
} Gate;

bool gate_begin(Gate *g, float db);
void gate_finish(Gate *g, float db, bool voice);
bool normalize_adf_frame(int32_t *words);
float measure(const int32_t *words, int16_t *pcm);
bool detector_init(void);
void detector_rearm(void);
bool process_frame(const int32_t *words);

extern volatile float level_db;
extern volatile int vad_result, vad_raw;
extern volatile Gate status;
