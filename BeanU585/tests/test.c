#include "detector.h"
#include "clock_plan.h"
#include "recorder.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int32_t audio[SAMPLES];
extern void test_disk_format(int exfat);

static void check_idle_path(void)
{
    int16_t reference[SAMPLES];
    assert(BEAN_SYSCLK_HZ / 16 == 2304000 && BEAN_ADF_HZ / 64 == 384000);
    assert(BEAN_PDM_HZ == 3072000 && BEAN_PCM_HZ == 48000);
    for (unsigned i=0; i<SAMPLES; ++i) {
        double tone=sin(6.28318530718*i/48);
        audio[i]=(int32_t)(tone*8388608*pow(10,-37.0/20)*0.5625)*256;
    }
    assert(!normalize_adf_frame(audio));
    assert(fabsf(measure(audio,NULL)-94.0f)<0.03f);
    audio[0]=INT32_MIN;
    audio[1]=INT32_MAX;
    assert(normalize_adf_frame(audio));
    assert(audio[0]==INT32_MIN && audio[1]==8388607*256);
    puts("PASS: IM69D128S nominal sensitivity, ADF rate and clipping");
    uint32_t seed = 123;
    for (unsigned frame=0; frame<512; ++frame) {
        for (unsigned i=0; i<SAMPLES; ++i) {
            seed = seed*1664525u + 1013904223u;
            int32_t x = ((int32_t)seed >> 8) / (1 << (frame%23));
            if (frame==0) x = -8388608;
            if (frame==1) x = 8388607;
            if (frame==2) x = (i&1) ? 8388607 : -8388608;
            if (frame==3) x = 8300000 + (i&1 ? 3 : -3);
            audio[i] = x*256;
        }
        float idle = measure(audio, NULL);
        float full = measure(audio, reference);
        assert(fabsf(idle - full) < 0.01f);
    }
    // Adjacent amplitude steps around the 75 dB threshold, with DC offset.
    for (int amplitude=33340; amplitude<=33380; ++amplitude) {
        assert(detector_init());
        for (unsigned i=0; i<SAMPLES; ++i)
            audio[i] = (23000 + ((i&1) ? amplitude : -amplitude))*256;
        bool expected = measure(audio, reference) > THRESHOLD_DB;
        assert(process_frame(audio) == expected);
        assert((vad_raw >= 0) == expected);
    }
    memset(audio, 0, sizeof audio);
    puts("PASS: audio/SPI1/eMMC divisors, idle RMS, DC offset, full scale and threshold crossing");
}

static bool tick(Gate *g, float db, bool speech)
{
    gate_begin(g, db);
    gate_finish(g, db, speech);
    return g->active;
}

static void check_auto_timeouts(void)
{
    Gate g={0};
    float high=THRESHOLD_DB+1, low=THRESHOLD_DB-1;
    recorder_frame(audio,THRESHOLD_DB,tick(&g,THRESHOLD_DB,false));
    assert(!recording);
    for (unsigned i=1;i<=250;i++) {
        recorder_frame(audio,high,tick(&g,high,i==250));
        assert(recording && recorded_samples==320*i);
    }
    for (unsigned i=1;i<=250;i++) {
        recorder_frame(audio,high,tick(&g,high,false));
        assert(recording==(i<250));
    }
    assert(!sd_error && recorded_samples==160000);
    recorder_frame(audio,high,tick(&g,high,false));
    assert(!recording);
    recorder_frame(audio,low,tick(&g,low,false));
    recorder_frame(audio,high,tick(&g,high,true));
    assert(recording && recorded_samples==320);
    for (unsigned i=1;i<=251;i++) {
        recorder_frame(audio,low,tick(&g,low,true));
        assert(recording==(i<=250));
    }
    assert(!sd_error && recorded_samples==252*320);
    puts("PASS: auto recording, voice at deadline, 10 s file, quiet timeout and rearm");
}

int main(int argc, char **argv)
{
    check_idle_path();
    Gate g = {0};
    const float low = THRESHOLD_DB - 1, high = THRESHOLD_DB + 1;
    assert(!tick(&g,THRESHOLD_DB,false));
    for (int i=0;i<249;i++) assert(tick(&g,high,false));
    assert(!tick(&g,high,false));
    assert(!tick(&g,high + 1,false));
    assert(!tick(&g,THRESHOLD_DB,false));
    for (int i=0;i<249;i++) assert(tick(&g,high,false));
    assert(tick(&g,high,true)); // voice on deadline
    for (int i=0;i<249;i++) assert(tick(&g,high,false));
    assert(!tick(&g,high,false));
    assert(!tick(&g,low,false));
    assert(tick(&g,high,true));
    for (int i=0;i<249;i++) assert(tick(&g,low,true));
    assert(tick(&g,THRESHOLD_DB,true));
    for (int i=0;i<250;i++) assert(tick(&g,low,true));
    assert(!tick(&g,low,true)); // >5 s quiet even with voice
    puts("PASS: gate, voice timeout, independent quiet timeout, rearm");
    assert(detector_init());
    assert(!process_frame(audio) && vad_result == -1 && level_db == 0);
    for (unsigned i=0;i<SAMPLES;i++) {
        double v = 420426.0 * sin(6.28318530718 * i / 48.0);
        audio[i] = ((int32_t)v + 15000)*256;
    }
    assert(process_frame(audio) && fabsf(level_db-94.0f)<0.02f);
    assert(vad_result == 0);
    // A sustained loud major chord can trip the level gate but must not
    // restart the silence timer. Repeat a one-second chord for six seconds.
    assert(detector_init());
    test_disk_format(0);
    assert(recorder_mount());
    for (unsigned frame=0; frame<300; ++frame) {
        for (unsigned i=0; i<SAMPLES; ++i) {
            double t=6.28318530718*((frame%50)*SAMPLES+i)/48000.0;
            double chord=sin(220*t)+sin(275*t)+sin(330*t);
            audio[i]=(int32_t)(55000*chord)*256;
        }
        bool on=process_frame(audio);
        recorder_frame(audio,level_db,on);
        assert(level_db>THRESHOLD_DB && vad_result!=1);
        assert(on == (frame+1 < TIMEOUT_MS/FRAME_MS));
        assert(recording==on && !sd_error);
    }
    assert(recorded_samples==80000);
    uint8_t req[REQUEST_MAX]={1}, reply[VALUE_MAX];
    size_t n=recorder_request(BEAN_FILE,req,7,reply);
    assert(n>15 && !reply[0] && n-15<=sizeof req-7);
    memcpy(req+7,reply+15,n-15);
    req[0]=2;
    assert(recorder_request(BEAN_FILE,req,n-8,reply)>=75 && !reply[0]);
    assert(!memcmp(reply+15,"RIFF",4) && get32(reply+63)==80000);
    puts("PASS: 6 s sustained chord, VAD rejected, auto WAV readback exactly 5 s");
    check_auto_timeouts();
    assert(detector_init());
    memset(audio,0,sizeof audio);
    for (int i=0;i<260;i++) process_frame(audio);
    assert(!status.active && vad_result == -1);
    puts("PASS: 1 kHz 94 dB, DC removal, libfvad and silence");
    if (argc == 2) {
        FILE *fp = fopen(argv[1],"rb");
        assert(fp);
        int16_t buf[SAMPLES];
        int hits=0, total=0;
        while (fread(buf, sizeof *buf, SAMPLES, fp)==SAMPLES) {
            for (unsigned i=0;i<SAMPLES;i++) audio[i]=(int32_t)buf[i]*4096;
            process_frame(audio);
            hits += vad_result==1;
            total++;
        }
        fclose(fp);
        printf("Speech frames: %d/%d\n", hits,total);
        assert(hits>0 && hits<total);
    }
}
