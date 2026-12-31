#include "detector.h"
#include "power.h"
#include "fvad.h"
#include <math.h>
#include <stddef.h>

volatile float level_db;
volatile int vad_result = -1, vad_raw = -1;
volatile Gate status;
static Gate gate;
static Fvad *vad;
static int16_t pcm[SAMPLES];

// Only a new crossing can restart a session after sustained loud noise.
bool gate_begin(Gate *g, float db)
{
    if (db <= THRESHOLD_DB) g->inhibited = false;
    if (g->active || g->inhibited || db <= THRESHOLD_DB) return false;
    *g = (Gate){ .active = true };
    return true;
}

void gate_finish(Gate *g, float db, bool voice)
{
    if (!g->active) return;
    g->no_voice_ms = voice ? 0 : g->no_voice_ms + FRAME_MS;
    g->quiet_ms = db < THRESHOLD_DB ? g->quiet_ms + FRAME_MS : 0;
    // A long initial window may span more than five seconds of quiet.
    // Accept speech even on its last frame before applying the stop timers.
    if (voice && !g->confirmed) {
        g->confirmed = true;
        if (g->quiet_ms > TIMEOUT_MS) g->quiet_ms = 0;
    }
    bool expired = g->confirmed
        ? (g->no_voice_ms >= TIMEOUT_MS || g->quiet_ms > TIMEOUT_MS)
        : g->no_voice_ms >= voice_window_seconds * 1000u;
    if (expired) {
        g->active = false;
        g->inhibited = db > THRESHOLD_DB;
    }
}

// IM69D128S: -37 dBFS at 94 dB SPL. Sinc5 /16, SCALE=1 and reshape
// give 16^5 * 1.5 * 3 / 2^23 = 0.5625 of full scale. Restore the existing
// -26 dBFS detector/recorder reference: 10^(11/20)/0.5625 ~= 101/16.
bool normalize_adf_frame(int32_t *words)
{
    bool clipped=false;
    for (unsigned i=0; i<SAMPLES; ++i) {
        int32_t x=((words[i] >> 8)*101)/16;
        if (x>8388607) { x=8388607; clipped=true; }
        if (x< -8388608) { x=-8388608; clipped=true; }
        words[i]=x*256;
    }
    return clipped;
}

static float level_from_energy(float energy)
{
    if (energy == 0) return 0;
    // Full-scale sine RMS * 10^(-26/20) is the nominal 94 dB SPL reference.
    const float ref = 297286.0f;
    return fmaxf(0, 94.0f + 10.0f * log10f(energy / (SAMPLES * ref * ref))
                    + CAL_OFFSET_DB);
}

// Normalized 24-bit signed samples in bits 31..8. Remove frame DC.
float measure(const int32_t *words, int16_t *out)
{
    int64_t sum = 0;
    if (!out) {
        // Idle: one pass, no PCM stores. At 960 signed 24-bit samples both
        // sums and the DC correction fit in int64_t, even at full scale.
        int64_t squares = 0;
        for (unsigned i=0; i<SAMPLES; ++i) {
            int32_t x = words[i] >> 8;
            sum += x;
            squares += (int64_t)x * x;
        }
        int64_t mean = sum / SAMPLES;
        return level_from_energy((float)(squares - mean * (2*sum - mean*SAMPLES)));
    }
    for (unsigned i=0; i<SAMPLES; ++i) sum += words[i] >> 8;
    int32_t mean = (int32_t)(sum / SAMPLES);
    float energy = 0;
    for (unsigned i=0; i<SAMPLES; ++i) {
        int32_t x = (words[i] >> 8) - mean;
        energy += (float)x * (float)x;
        // Optional gain only in the speech branch.
        int32_t y = x * VAD_GAIN / 256;
        out[i] = (int16_t)(y > 32767 ? 32767 : (y < -32768 ? -32768 : y));
    }
    return level_from_energy(energy);
}

// Estimate voiced pitch from two frames decimated to 8 kHz.
// Fixed notes often pass WebRTC VAD, but have little local pitch movement.
enum { BLOCK = SAMPLES / 6, WINDOW = 16 };
typedef struct {
    float signal[BLOCK * 2], previous;
    unsigned changes, voiced, frames;
} SpeechFilter;
static SpeechFilter filter;

static float pitch_period(bool raw)
{
    float *s = filter.signal;
    for (unsigned i = 0; i < BLOCK; ++i) {
        int sum = 0;
        for (unsigned j = 0; j < 6; ++j) sum += pcm[6*i+j];
        s[i] = s[i+BLOCK];
        s[i+BLOCK] = (float)sum;
    }
    // Keep both frames for the next voiced sample, but skip 91 correlations
    // when WebRTC has already rejected this one.
    if (!raw) return 0;
    float power = 0;
    for (unsigned i=BLOCK; i<2*BLOCK; ++i) power += s[i]*s[i];
    if (power < 1) return 0;
    float corr[110] = {0};
    float best = 0;
    for (unsigned lag=18; lag<=108; ++lag) {
        float dot=0, delayed=0;
        for (unsigned i=BLOCK; i<2*BLOCK; ++i) {
            float y = s[i-lag];
            dot += s[i]*y;
            delayed += y*y;
        }
        corr[lag] = 2*dot/(power+delayed);
        if (corr[lag] > best) best = corr[lag];
    }
    // Prefer the shortest strong peak, then refine its position.
    for (unsigned i=19; i<108; ++i) {
        float a=corr[i-1], b=corr[i], c=corr[i+1];
        if (b >= 0.60f && b >= best-0.08f && b>a && b>=c)
            return (float)i + 0.5f*(c-a)/(2*b-a-c);
    }
    return 0;
}

static unsigned count_bits(unsigned n)
{
    unsigned count=0;
    while (n) { n &= n-1; ++count; }
    return count;
}

static bool speech_confirmed(bool raw)
{
    float period = pitch_period(raw);
    float delta = fabsf(period - filter.previous);
    bool moving = delta > 0.012f*filter.previous && delta < 0.14f*filter.previous;
    filter.previous = period;
    unsigned mask = (1u << WINDOW) - 1u;
    filter.changes = ((filter.changes << 1) | moving) & mask;
    filter.voiced = ((filter.voiced << 1) | (period > 0)) & mask;
    if (filter.frames < WINDOW) ++filter.frames;
    return raw && filter.frames >= 8 && count_bits(filter.voiced) >= 6
           && count_bits(filter.changes) >= 3;
}

bool detector_init(void)
{
    if (!vad) vad = fvad_new();
    gate = (Gate){0};
    status = gate;
    vad_raw = vad_result = -1;
    return vad != NULL;
}

void detector_rearm(void)
{
    // End the old voice window on manual save. The stop frame itself
    // cannot trigger a new clip. A new crossing resets the filter and VAD.
    gate=(Gate){.inhibited=true};
    status=gate;
    vad_raw=vad_result=-1;
}

bool process_frame(const int32_t *words)
{
    // Stable external power disables voice triggering, even after charging
    // ends. Keep metering, and never inherit an old VAD window on unplug.
    if (bean_power.docked) {
        float db=measure(words,NULL);
        level_db=db;
        gate=(Gate){.inhibited=db>THRESHOLD_DB};
        status=gate;
        vad_raw=vad_result=-1;
        return false;
    }
    float db;
    if (gate.active) {
        db = measure(words, pcm);
    } else {
        db = measure(words, NULL);
        // Match the original float decision at either side of the threshold.
        // Always generate PCM for the actual crossing frame, never skip it.
        if (fabsf(db - THRESHOLD_DB) < 0.01f || (!gate.inhibited && db > THRESHOLD_DB))
            db = measure(words, pcm);
    }
    level_db = db;
    if (gate_begin(&gate, db)) {
        filter = (SpeechFilter){0};
        fvad_reset(vad);
        fvad_set_sample_rate(vad, 48000);
        fvad_set_mode(vad, VAD_MODE);
    }
    vad_raw = gate.active ? fvad_process(vad, pcm, SAMPLES) : -1;
    vad_result = vad_raw < 0 ? -1 : (int)speech_confirmed(vad_raw == 1);
    gate_finish(&gate, db, vad_result == 1);
    status = gate;
    return gate.active;
}
