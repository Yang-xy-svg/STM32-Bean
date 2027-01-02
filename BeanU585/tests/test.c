#include "detector.h"
#include "clock_plan.h"
#include "recorder.h"
#include "power.h"
#include "ima.h"
#include "decimate.h"
#include "rtc_stamp.h"
#include "ff.h"
#include <assert.h>
#ifdef _MSC_VER
// FatFs defines its own Windows compatibility macros before UCRT math.h.
#undef isinf
#undef isnan
#endif
#include <math.h>
#include "dialogue.h"
#include <stdio.h>
#include <string.h>

static int32_t audio[SAMPLES];
extern void test_disk_format(int exfat);

static void check_green_light(void)
{
    uint8_t code[4],out[VALUE_MAX];
    assert(recorder_green_duty(0,true)==GREEN_PWM_TICKS);
    assert(recorder_green_duty(30,true)==GREEN_PWM_TICKS);
    assert(recorder_green_duty(UINT32_MAX,true)==GREEN_PWM_TICKS);
    assert(recorder_green_duty(0,true)==GREEN_PWM_TICKS);
    assert(!recorder_green_duty(1,false)); // Watch override for measurement
    put32(code,123456);
    assert(recorder_request(BEAN_PAIR,code,sizeof code,out)==1 && !out[0]);
    assert(!recorder_green_duty(100,true)); // pairing overrides steady green
    assert(recorder_green_duty(125,true)==GREEN_PWM_TICKS);
    assert(!recorder_green_duty(132,true));
    recorder_pair_clear();
    assert(recorder_green_duty(133,true)==GREEN_PWM_TICKS);
    puts("PASS: steady power LED at startup, counter wrap and after pairing");
}

static void check_charge_light(void)
{
    uint8_t code[4],out[VALUE_MAX];
    for (unsigned i=0;i<40;i++) {
        power_inputs(i,true,3); // input present, charger idle
        assert(recorder_green_duty(i,true)==GREEN_PWM_TICKS);
    }
    for (unsigned i=40;i<64;i++) {
        power_inputs(i,true,1);
        assert(recorder_green_duty(i,true)==GREEN_PWM_TICKS); // still debouncing
    }
    power_inputs(64,true,1);
    unsigned dim=recorder_green_duty(64,true);
    assert(dim>0 && dim<GREEN_PWM_TICKS/100);
    unsigned last=dim;
    for (unsigned i=1;i<=128;i++) {
        unsigned duty=recorder_green_duty(64+i,true);
        assert(duty>=dim && duty<GREEN_PWM_TICKS);
        assert(i<=64 ? duty>=last : duty<=last);
        if (i==64) assert(duty>GREEN_PWM_TICKS*3/4);
        assert(duty==recorder_green_duty(64+i,false)); // repeated SPI polls
        last=duty;
    }
    assert(last==dim && recorder_green_duty(193,true)<GREEN_PWM_TICKS);
    assert(recorder_green_duty(194,true)<GREEN_PWM_TICKS);
    put32(code,123456);
    assert(recorder_request(BEAN_PAIR,code,sizeof code,out)==1 && !out[0]);
    assert(!recorder_green_duty(200,true));
    assert(recorder_green_duty(225,false)==GREEN_PWM_TICKS);
    assert(!recorder_green_duty(232,true)); // inter-digit gap stays dark
    assert(recorder_green_duty(1600,true)==dim); // timeout resumes fading
    power_inputs(1601,true,3);
    assert(recorder_green_duty(1601,true)==GREEN_PWM_TICKS); // end of charge
    for (unsigned i=1602;i<=1626;i++) power_inputs(i,true,1);
    assert(recorder_green_duty(1626,false)==dim);
    power_inputs(1627,true,2);
    assert(!recorder_green_duty(1627,false)); // fault
    for (unsigned i=1628;i<=1652;i++) power_inputs(i,true,1);
    assert(recorder_green_duty(UINT32_MAX-63u,false)==dim);
    assert(recorder_green_duty(0,false)>GREEN_PWM_TICKS*3/4);
    power_inputs(1653,false,1);
    assert(recorder_green_duty(1,true)==GREEN_PWM_TICKS); // unplug even with stale STAT
    for (unsigned i=1654;i<1666;i++) power_inputs(i,true,2);
    assert(power_should_stop() && !recorder_green_duty(1666,true));
    power_init();
    power_voltage(3800);
    puts("PASS: charge-only breathing, fade cycle, pairing override, wrap, fault and unplug");
}

static void check_idle_path(void)
{
    int16_t reference[SAMPLES];
    assert(BEAN_SPI_HZ==4608000 && BEAN_SPI_SAFE_HZ==2304000);
    assert(BEAN_ADF_HZ / 64 == 384000);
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

static void only_wav(char *path,unsigned count);

static void check_auto_timeouts(void)
{
    Gate g={0};
    float high=THRESHOLD_DB+1, low=THRESHOLD_DB-1;
    recorder_frame(audio,THRESHOLD_DB,tick(&g,THRESHOLD_DB,false),false);
    assert(!recording);
    for (unsigned i=1;i<=250;i++) {
        recorder_frame(audio,high,tick(&g,high,i==250),i==250);
        assert(recording && recorded_samples==320*i);
    }
    for (unsigned i=1;i<=250;i++) {
        recorder_frame(audio,high,tick(&g,high,false),false);
        assert(recording==(i<250));
    }
    assert(!sd_error && recorded_samples==160000);
    char path[64];
    only_wav(path,160000); // last-frame speech preserves the first five seconds
    recorder_frame(audio,high,tick(&g,high,false),false);
    assert(!recording);
    recorder_frame(audio,low,tick(&g,low,false),false);
    recorder_frame(audio,high,tick(&g,high,true),true);
    assert(recording && recorded_samples==320);
    for (unsigned i=1;i<=251;i++) {
        recorder_frame(audio,low,tick(&g,low,true),true);
        assert(recording==(i<=250));
    }
    assert(!sd_error && recorded_samples==252*320);
    puts("PASS: auto recording, voice at deadline, 10 s file, quiet timeout and rearm");
}

extern void test_disk_remove(void);
extern void test_disk_restore(void);
extern void test_disk_blank(int fill,int foreign);
extern unsigned test_write_calls;

static bool control(const char *cmd)
{
    uint8_t out[VALUE_MAX];
    return recorder_request(BEAN_CONTROL,(const uint8_t *)cmd,strlen(cmd),out)==1 && !out[0];
}

static void scan_blank(bool external)
{
    storage_request=STORAGE_INIT_BLANK;
    unsigned calls=0;
    do {
        recorder_provision_step(external);
        assert(++calls<=8388608u);
    } while (storage_scan);
}

extern void (*test_last_sector_hook)(void);
static void cancel_last_read(void) { storage_request=0; }
static void sag_last_read(void) { power_voltage(3700); }

static void check_provisioning(void)
{
    test_disk_blank(0,1);
    assert(!recorder_mount() && sd_error==FR_NO_FILESYSTEM);
    recorder_service(1);
    recorder_service(2000);
    assert(!test_write_calls);
    scan_blank(true); // a caller's "external" alone must not bypass the detector
    assert(storage_result==3 && !test_write_calls);
    scan_blank(false); // battery mode must also catch the last foreign byte
    assert(storage_result==4 && !test_write_calls && !sd_mounted);
    test_disk_blank(0,0);
    power_voltage(3700);
    scan_blank(false);
    assert(storage_result==3 && !test_write_calls && !storage_scan);
    power_voltage(3701);
    storage_request=STORAGE_INIT_BLANK;
    recorder_provision_step(false);
    assert(storage_scan && storage_sector==1);
    power_voltage(0);
    recorder_provision_step(false);
    assert(storage_result==3 && !test_write_calls && !storage_scan);
    power_voltage(3800);
    test_last_sector_hook=sag_last_read;
    scan_blank(false);
    test_last_sector_hook=NULL;
    assert(storage_result==3 && !test_write_calls && storage_sector==storage_sectors);
    power_voltage(3800);
    storage_request=STORAGE_INIT_BLANK;
    recorder_provision_step(false);
    assert(storage_scan);
    for (unsigned i=0;i<30;i++) power_inputs(i,true,1);
    recorder_provision_step(true);
    assert(storage_result==3 && !storage_scan && !test_write_calls);
    puts("PASS: battery provisioning threshold, ADC fault, last-read sag, nonblank media and source change");
    test_disk_blank(0,1);
    scan_blank(true);  // only the last byte of the last sector is nonblank
    assert(!test_write_calls && storage_result==4 && !sd_mounted);
    test_disk_blank(255,0);
    assert(!recorder_mount() && sd_error==FR_NO_FILESYSTEM);
    test_last_sector_hook=cancel_last_read;
    scan_blank(true);
    test_last_sector_hook=NULL;
    assert(storage_result==3 && !test_write_calls && storage_sector==storage_sectors);
    storage_request=STORAGE_INIT_BLANK;
    recorder_provision_step(false);
    assert(!storage_scan && storage_result==3 && !test_write_calls);
    storage_request=STORAGE_INIT_BLANK;
    recorder_provision_step(true);
    assert(storage_scan && storage_sector==1);
    recorder_provision_step(false);
    assert(!storage_scan && !test_write_calls && storage_result==3);
    storage_request=STORAGE_INIT_BLANK;
    recorder_provision_step(true);
    test_disk_remove();
    recorder_provision_step(true);
    assert(!storage_scan && storage_result==5 && !test_write_calls);
    test_disk_restore();
    scan_blank(true);
    assert(storage_result==2 && sd_mounted && test_write_calls);
    unsigned writes=test_write_calls;
    scan_blank(true);
    assert(sd_mounted && storage_result==3 && test_write_calls==writes);
    puts("PASS: blank eMMC, last-sector data veto, supply loss, I/O fault, mounted volume protected");
    extern void test_disk_large(void);
    test_disk_large();
    assert(!recorder_mount() && sd_error==FR_NO_FILESYSTEM);
    for (unsigned i=30;i<36;i++) power_inputs(i,false,3);
    power_voltage(3701);
    scan_blank(false);
    assert(sd_mounted && storage_result==2 && storage_sector==8388608u);
    FATFS *fs;
    DWORD free_clusters;
    assert(f_getfree("0:",&free_clusters,&fs)==FR_OK && free_clusters>125000u);
    assert(fs->fs_type==FS_FAT32 && fs->n_fats==2 && fs->csize==64);
    assert(control("REC_ON"));
    recorder_frame(audio,50,false,false);
    assert(control("REC_OFF"));
    assert(recorder_mount());
    uint8_t list[]={5,1},out[VALUE_MAX];
    assert(recorder_request(BEAN_A4,list,2,out)>=33 && !out[0] && get32(out+1)==316u);
    power_voltage(3800);
    puts("PASS: battery-only virtual 4 GiB full scan, dual FAT32, 32 KiB clusters, first record and remount");
}

static void put_file(const char *path, const uint8_t *data, unsigned len)
{
    FIL f;
    UINT n=0;
    assert(f_open(&f,path,FA_CREATE_NEW|FA_WRITE)==FR_OK);
    assert(f_write(&f,data,len,&n)==FR_OK && n==len);
    assert(f_close(&f)==FR_OK);
}

static unsigned read_wav(const char *path, unsigned size)
{
    FIL f;
    uint8_t h[IMA_HEADER];
    UINT n=0;
    assert(f_open(&f,path,FA_READ)==FR_OK);
    assert(f_size(&f)==size && f_read(&f,h,sizeof h,&n)==FR_OK && n==sizeof h);
    assert(f_close(&f)==FR_OK);
    assert(!memcmp(h,"RIFF",4) && get32(h+4)==size-8 && get32(h+56)==size-IMA_HEADER);
    return get32(h+48);
}

static void check_recovery(int exfat)
{
    test_disk_format(exfat);
    assert(recorder_mount());
    uint8_t data[IMA_HEADER+2*IMA_BLOCK+17]={0};
    ima_header(data,0,0);
    put_file("0:/BEAN/1600000000-tf-001001.tmp",data,sizeof data);
    ima_header(data,321,IMA_BLOCK);
    put_file("0:/BEAN/1600000000-tf-001002.tmp",data,IMA_HEADER+IMA_BLOCK);
    put_file("0:/BEAN/1600000000-tf-001003.tmp",data,IMA_HEADER+IMA_BLOCK);
    put_file("0:/BEAN/1600000000-tf-001003.wav",data,IMA_HEADER+IMA_BLOCK);
    put_file("0:/BEAN/other.tmp",data,sizeof data);
    data[IMA_HEADER+2]=89;
    put_file("0:/BEAN/1600000000-tf-001004.tmp",data,sizeof data);
    unsigned before=storage_recovered;
    assert(recorder_mount() && storage_recovered==before+2);
    assert(read_wav("0:/BEAN/1600000000-tf-001001.wav",572)==1010);
    assert(read_wav("0:/BEAN/1600000000-tf-001002.wav",316)==321);
    assert(read_wav("0:/BEAN/1600000000-tf-001003.wav",316)==321);
    assert(f_stat("0:/BEAN/1600000000-tf-001003.tmp",NULL)==FR_OK);
    assert(f_stat("0:/BEAN/1600000000-tf-001004.tmp",NULL)==FR_OK);
    assert(f_stat("0:/BEAN/other.tmp",NULL)==FR_OK && storage_skipped==2);
    // Simulate losing power after the candidate closed, before unlink.
    ima_header(data,0,0);
    memcpy(data,"BVA1",4);
    data[IMA_HEADER+2]=0;
    put_file("0:/BEAN/1600000000-tf-001005.tmp",data,IMA_HEADER+IMA_BLOCK);
    put_file("0:/BEAN/foreign.tmp",data,IMA_HEADER+IMA_BLOCK);
    data[20]^=1;
    put_file("0:/BEAN/1600000000-tf-001006.tmp",data,IMA_HEADER+IMA_BLOCK);
    assert(recorder_mount() && storage_recovered==before+2);
    assert(f_stat("0:/BEAN/1600000000-tf-001005.tmp",NULL)==FR_NO_FILE);
    assert(f_stat("0:/BEAN/1600000000-tf-001005.wav",NULL)==FR_NO_FILE);
    assert(f_stat("0:/BEAN/foreign.tmp",NULL)==FR_OK);
    assert(f_stat("0:/BEAN/1600000000-tf-001006.tmp",NULL)==FR_OK);
    // Interrupt a real recording after one persisted 128-block checkpoint.
    assert(control("REC_ON"));
    for (unsigned i=0;i<210;i++) recorder_frame(audio,80,false,false);
    test_disk_remove();
    for (unsigned i=0;i<12;i++) recorder_frame(audio,80,false,false);
    assert(!recording && !sd_mounted && sd_error);
    unsigned tries=storage_retries;
    recorder_service(0xffffffc0u);
    recorder_service(35);
    assert(storage_retries==tries);
    recorder_service(36);
    assert(!sd_mounted && storage_retries==tries+1);
    test_disk_restore();
    recorder_service(235);
    assert(!sd_mounted);
    recorder_service(236);
    assert(sd_mounted && storage_recovered==before+3 && storage_last_error);
    assert(control("REC_ON"));
    recorder_frame(audio,80,false,false);
    assert(recorder_shutdown() && !recording);
    printf("PASS: %s interrupted write, wrap-safe remount backoff, recovery, tail and collision protection\n",
           exfat ? "exFAT":"FAT32");
}

static void pause_recording(void)
{
    uint8_t pause=0x1c,out[VALUE_MAX];
    assert(recorder_request(BEAN_A4,&pause,1,out)==1 && !out[0] && recording_paused);
    unsigned writes=test_write_calls;
    assert(recorder_request(BEAN_A4,&pause,1,out)==1 && !out[0] && test_write_calls==writes);
}

static void only_wav(char *path,unsigned count)
{
    uint8_t out[VALUE_MAX],list[]={5,1};
    size_t n=recorder_request(BEAN_A4,list,sizeof list,out);
    assert(n>=33 && n<=37 && !out[0]);
    out[n]=0;
    snprintf(path,64,"0:/BEAN/%.28s",(char*)out+9);
    unsigned size=IMA_HEADER+((count+IMA_SAMPLES-1)/IMA_SAMPLES)*IMA_BLOCK;
    assert(get32(out+1)==size && read_wav(path,size)==count);
    list[1]=0;
    assert(recorder_request(BEAN_A4,list,2,out)==1 && out[0]==1);
}

static void assert_no_captures(void)
{
    DIR dir;
    FILINFO item;
    assert(f_opendir(&dir,"0:/BEAN")==FR_OK);
    do {
        assert(f_readdir(&dir,&item)==FR_OK);
        assert(!strstr(item.fname,"-tf-"));
    } while (item.fname[0]);
    assert(f_closedir(&dir)==FR_OK);
}

static bool write_settings(uint8_t db,uint8_t seconds)
{
    uint8_t set[]={BEAN_VAD,'B','V',1,db,seconds},out[VALUE_MAX];
    size_t n=recorder_request(BEAN_A4,set,sizeof set,out);
    if (n==1 && out[0]) return false;
    assert(n==3 && !out[0] && out[1]==db && out[2]==seconds);
    return true;
}

static void reload_settings(unsigned db,unsigned seconds)
{
    // Drop the live values before mounting the same virtual eMMC.
    threshold_db=voice_window_seconds=0;
    assert(recorder_mount());
    uint8_t get[]={BEAN_VAD,'B','V',1},out[VALUE_MAX];
    assert(recorder_request(BEAN_A4,get,sizeof get,out)==3 && !out[0]);
    assert(threshold_db==db && voice_window_seconds==seconds);
    assert(out[1]==db && out[2]==seconds);
}

static void check_saved_settings(int exfat)
{
    extern void test_disk_fail_next_sync(void);
    extern void test_disk_cut_after(int successful_writes);
    test_disk_format(exfat);
    reload_settings(75,5);
    unsigned writes=test_write_calls;
    assert(!write_settings(29,8) && !write_settings(65,31));
    assert(write_settings(75,5) && test_write_calls==writes);
    assert(write_settings(65,8) && recorder_shutdown());
    reload_settings(65,8);
    writes=test_write_calls;
    assert(write_settings(65,8) && test_write_calls==writes);
    assert(control("REC_ON"));
    assert(!write_settings(40,10) && !control("VAD_DB:40"));
    pause_recording();
    assert(!write_settings(40,10) && !control("VAD_DB:40"));
    assert(control("REC_OFF"));
    power_voltage(0);
    writes=test_write_calls;
    assert(!write_settings(40,10) && test_write_calls==writes);
    power_voltage(3800);
    reload_settings(65,8);
    assert(control("VAD_DB:70")); // legacy interface keeps the window
    reload_settings(70,8);
    assert(write_settings(30,30));
    reload_settings(30,30);
    uint8_t list[]={5,1},out[VALUE_MAX];
    assert(recorder_request(BEAN_A4,list,sizeof list,out)==1 && out[0]==1);
    // Corrupt the newest slot without changing its size or version.
    FIL f;
    UINT n;
    uint8_t other=60;
    assert(f_open(&f,"0:/BEAN/VAD1.BIN",FA_WRITE)==FR_OK);
    assert(f_lseek(&f,8)==FR_OK && f_write(&f,&other,1,&n)==FR_OK && n==1);
    assert(f_close(&f)==FR_OK);
    reload_settings(70,8);
    test_disk_fail_next_sync();
    assert(!write_settings(85,7) && threshold_db==70 && voice_window_seconds==8);
    reload_settings(70,8);
    assert(write_settings(100,1));
    reload_settings(100,1);
    // Interrupt each write of an update. The two values must never mix.
    writes=test_write_calls;
    assert(write_settings(55,22));
    unsigned calls=test_write_calls-writes;
    assert(calls>=2);
    for (unsigned i=0;i<calls;i++) {
        test_disk_format(exfat);
        reload_settings(75,5);
        assert(write_settings(65,8) && write_settings(100,1));
        test_disk_cut_after((int)i);
        assert(!write_settings(55,22));
        assert(threshold_db==100 && voice_window_seconds==1);
        test_disk_cut_after(-1);
        test_disk_restore();
        threshold_db=voice_window_seconds=0;
        assert(recorder_mount());
        // A cut after the final data write can lose only the ACK.
        assert((threshold_db==100 && voice_window_seconds==1) ||
               (threshold_db==55 && voice_window_seconds==22));
    }
    test_disk_format(exfat);
    reload_settings(75,5);
    printf("PASS: %s VAD persistence, CRC fallback, failed sync and %u power cuts\n",
           exfat ? "exFAT":"FAT32",calls);
}

static void check_adjustable_window(void)
{
    test_disk_format(0);
    assert(recorder_mount());
    uint8_t set[]={BEAN_VAD,'B','V',1,65,1}, out[VALUE_MAX];
    Gate g={0};
    unsigned lost=voice_discarded;
    assert(recorder_request(BEAN_A4,set,sizeof set,out)==3 && !out[0]);
    assert(THRESHOLD_DB==65 && voice_window_seconds==1);
    recorder_frame(audio,65,tick(&g,65,false),false);
    assert(!recording);
    for (int i=1;i<=50;i++) {
        recorder_frame(audio,66,tick(&g,66,false),false);
        assert(recording==(i<50));
    }
    assert(voice_discarded==lost+1 && recorded_samples==16000);
    assert_no_captures();
    set[5]=8;
    assert(recorder_request(BEAN_A4,set,sizeof set,out)==3 && !out[0]);
    recorder_frame(audio,60,tick(&g,60,false),false);
    for (int i=1;i<=400;i++) {
        float db=i==1 ? 70 : 60;
        recorder_frame(audio,db,tick(&g,db,i==400),i==400);
        assert(recording);
    }
    for (int i=1;i<=250;i++) {
        recorder_frame(audio,70,tick(&g,70,false),false);
        assert(recording==(i<250));
    }
    char path[64];
    only_wav(path,13*16000);
    set[4]=75; set[5]=5;
    assert(recorder_request(BEAN_A4,set,sizeof set,out)==3 && !out[0]);
    puts("PASS: 65 dB crossing, 1 s discard, 8 s final-frame speech, 5 s stop");
}

static void check_voice_files(int exfat)
{
    test_disk_format(exfat);
    assert(recorder_mount());
    unsigned discarded=voice_discarded;
    uint8_t out[VALUE_MAX],poll[]={0x30,0xa4,0};
    assert(recorder_request(BEAN_A4,poll,3,out)>=3);
    // Only the filtered result may confirm an automatic file.
    for (int run=0;run<2;run++) {
        recorder_frame(audio,40,false,false);
        for (unsigned i=1;i<=250;i++) {
            recorder_frame(audio,90,i<250,false);
            assert(recording==(i<250));
        }
        assert(recorder_request(BEAN_A4,poll,1,out)==3 && out[1]==0x1b && !out[2]);
        assert(recorder_request(BEAN_A4,poll,1,out)==3 && !out[1] && !out[2]);
        assert_no_captures();
    }
    assert(voice_discarded==discarded+2);
    for (int i=0;i<76;i++) assert(!recorder_key(false));
    // A manual takeover after the first normal sync deadline retains audio.
    for (unsigned i=0;i<230;i++) recorder_frame(audio,90,true,false);
    assert(control("REC_ON"));
    for (unsigned i=0;i<80;i++) recorder_frame(audio,40,false,false);
    assert(recording && control("REC_OFF"));
    char name[64];
    only_wav(name,310*320);
    for (unsigned i=0;i<250;i++) recorder_frame(audio,90,i<249,false);
    assert(!recording && voice_discarded==discarded+3);
    assert(recorder_mount());
    only_wav(name,310*320); // no stale confirmation and no loss of older clips
    // Pause is an explicit intervention too.
    for (unsigned i=0;i<220;i++) recorder_frame(audio,90,true,false);
    pause_recording();
    assert(control("REC_ON"));
    for (unsigned i=0;i<60;i++) recorder_frame(audio,40,false,false);
    assert(recording && control("REC_OFF"));
    assert(voice_discarded==discarded+3 && !sd_error);
    printf("PASS: %s noise retries, no false save event, older WAV, App takeover and pause retained\n",
           exfat ? "exFAT":"FAT32");
}

static void key_tick(bool pressed,bool loud)
{
    for (unsigned i=0;i<SAMPLES;i++) audio[i]=loud ? ((i&1) ? 100000 : -100000)*256 : 0;
    assert(!recorder_key(pressed));
    if (record_toggle && recording) detector_rearm();
    bool active=process_frame(audio);
    recorder_frame(audio,level_db,active,vad_result==1);
}

static void check_key_takeover(void)
{
    // The initial power-on press is ignored until the first stable release.
    for (int i=0;i<260;i++) key_tick(true,false);
    for (int i=0;i<3;i++) key_tick(false,false);
    assert(!recording && !record_toggle);

    enum { N=522, SIZE=IMA_HEADER+((N*320+IMA_SAMPLES-1)/IMA_SAMPLES)*IMA_BLOCK };
    static uint8_t reference[SIZE],actual[SIZE];
    for (unsigned pass=0;pass<2;pass++) {
        test_disk_format(0);
        assert(recorder_mount() && detector_init());
        if (!pass) assert(control("REC_ON"));
        for (unsigned frame=1;frame<=N;frame++) {
            // Frame 250 is the automatic timeout, inside the first press.
            // Include a fresh loud period immediately before the second press.
            bool take=pass && frame>=248 && frame<=252;
            bool stop=pass && frame>=N-6 && frame<=N-2;
            key_tick(take || stop,frame==1 || frame>510);
            assert(recording && !recording_paused && recorded_samples==320*frame);
        }
        if (pass) key_tick(false,true); // release confirmed on the next frame
        else assert(control("REC_OFF"));
        assert(!recording && !sd_error);
        char path[64];
        only_wav(path,N*320);
        FIL file;
        UINT read=0;
        assert(f_open(&file,path,FA_READ)==FR_OK);
        assert(f_read(&file,pass ? actual:reference,SIZE,&read)==FR_OK && read==SIZE);
        assert(f_close(&file)==FR_OK);
        if (!pass) {
            detector_rearm();
            key_tick(false,false);
        }
    }
    assert(!memcmp(reference,actual,SIZE));
    key_tick(false,true);
    assert(!recording); // same loud period must not restart the file
    key_tick(false,false);
    key_tick(false,true);
    assert(recording && recorded_samples==320);
    for (int i=0;i<249;i++) key_tick(false,false);
    assert(!recording && recorded_samples==80000);
    // An idle click can itself cross the threshold. Do not stop on release.
    for (int i=0;i<6;i++) key_tick(i<3,i==0);
    for (int i=0;i<260;i++) key_tick(false,false);
    assert(recording && recorded_samples==266*320);
    for (int i=0;i<6;i++) key_tick(i<3,false);
    assert(!recording);
    // A contact bounce shorter than 60 ms must not take over.
    key_tick(false,true);
    key_tick(true,false);
    for (int i=0;i<248;i++) key_tick(false,false);
    assert(!recording && !sd_error);
    puts("PASS: power-on key, takeover across deadline, exact WAV continuity, manual stop, immediate rearm and bounce");
}

static void check_dock_recording(int exfat)
{
    char path[64];
    uint8_t out[VALUE_MAX], poll[]={0x30,0xa4,0};
    uint8_t start=0x1b,resume=0x1f,stop=0x1d;
    unsigned lost=voice_discarded;
    power_init();
    power_voltage(3800);
    test_disk_format(exfat);
    assert(recorder_mount() && detector_init());
    key_tick(false,false);
    key_tick(false,true);
    assert(recording && status.active);
    for (unsigned i=0;i<5;i++) {
        power_inputs(i,true,1);
        key_tick(false,true);
        assert(recording==(i<4)); // stable VBUS, not the later STAT confirmation
    }
    assert(voice_discarded==lost+1 && !bean_power.charge);
    assert_no_captures();
    for (unsigned i=5;i<310;i++) {
        power_inputs(i,true,1);
        key_tick(false,i%3!=0);
        assert(!status.active && vad_raw==-1 && vad_result==-1 && !recording);
        assert((level_db>THRESHOLD_DB)==(i%3!=0));
    }
    assert(bean_power.charge==1);
    recorder_frame(audio,95,true,true); // stale gate cannot open a file
    assert(!recording);
    assert_no_captures();

    // Record manually through end-of-charge. Even loud input stays manual.
    for (int i=0;i<6;i++) key_tick(i<3,true);
    assert(recording && recorded_samples==320 && recorder_green_duty(310,true)>0);
    for (unsigned i=310;i<610;i++) {
        power_inputs(i,true,3);
        key_tick(false,false);
    }
    assert(recording && recorded_samples==301*320 && recorder_green_duty(610,true)==GREEN_PWM_TICKS);
    for (int i=0;i<6;i++) key_tick(i<3,true);
    assert(!recording && !sd_error);
    only_wav(path,306*320);
    key_tick(false,false);
    key_tick(false,true);
    assert(!recording && vad_result==-1); // still plugged in, not charging

    test_disk_format(exfat);
    assert(recorder_mount());
    assert(recorder_request(BEAN_A4,&start,1,out)==1 && !out[0]);
    key_tick(false,true);
    pause_recording();
    for (unsigned i=610;i<640;i++) power_inputs(i,true,1);
    key_tick(false,true);
    assert(recording_paused && recorded_samples==320 && bean_power.charge==1);
    assert(recorder_request(BEAN_A4,&resume,1,out)==1 && !out[0]);
    for (unsigned i=640;i<645;i++) {
        power_inputs(i,false,3);
        key_tick(false,true);
    }
    assert(recording && !bean_power.docked && !status.active);
    assert(recorder_request(BEAN_A4,&stop,1,out)==1 && !out[0]);
    only_wav(path,6*320);
    key_tick(false,true);
    assert(!recording); // sustained noise on unplug cannot retrigger
    key_tick(false,false);
    key_tick(false,true);
    assert(recording && status.active);
    assert(control("REC_ON")); // App takeover survives a new insertion
    for (unsigned i=645;i<650;i++) {
        power_inputs(i,true,1);
        key_tick(false,true);
    }
    assert(recording && recorded_samples==6*320 && control("REC_OFF"));

    // Confirmed speech closes once at insertion and notifies the App.
    for (unsigned i=650;i<655;i++) power_inputs(i,false,3);
    test_disk_format(exfat);
    assert(recorder_mount() && recorder_request(BEAN_A4,poll,3,out)>=3);
    recorder_frame(audio,90,true,true);
    for (unsigned i=655;i<660;i++) {
        power_inputs(i,true,3);
        recorder_frame(audio,90,true,true);
    }
    assert(!recording && !sd_error && voice_discarded==lost+1);
    assert(recorder_request(BEAN_A4,poll,1,out)==3 && out[1]==0x1b);
    assert(recorder_request(BEAN_A4,poll,1,out)>11 && out[1]==0x1d && !out[2]);
    only_wav(path,5*320);
    power_init();
    power_voltage(3800);
    printf("PASS: %s dock disables voice only, manual/App, full, unplug, takeover and auto close\n",
           exfat ? "exFAT":"FAT32");
}

static void check_pause_cut(int exfat)
{
    // 20 ms, 240 ms, exact block boundary, after periodic sync.
    const unsigned frames[]={1,12,101,210};
    char path[64];
    for (unsigned i=0;i<sizeof frames/sizeof frames[0];i++) {
        test_disk_format(exfat);
        assert(recorder_mount() && control("REC_ON"));
        for (unsigned j=0;j<frames[i];j++) recorder_frame(audio,50,false,false);
        pause_recording();
        test_disk_remove();
        assert(!recorder_shutdown() && !recording && !sd_mounted);
        test_disk_restore();
        assert(recorder_mount());
        only_wav(path,frames[i]*320);
    }
    printf("PASS: %s pause + loss restores exact 320, 3840, 32320 and 67200 samples\n",
           exfat ? "exFAT":"FAT32");
}

static void check_pause_audio(int exfat)
{
    // The padded snapshot must never change a nibble of the live recording.
    static uint8_t baseline[40000],actual[40000];
    enum { FRAMES=215, SIZE=IMA_HEADER+((FRAMES*320+IMA_SAMPLES-1)/IMA_SAMPLES)*IMA_BLOCK };
    _Static_assert(SIZE<=sizeof baseline,"pause test buffer");
    for (unsigned run=0;run<3;run++) {
        test_disk_format(exfat);
        assert(recorder_mount() && control("REC_ON"));
        uint32_t x=757;
        for (unsigned j=1;j<=FRAMES;j++) {
            for (unsigned i=0;i<SAMPLES;i++) {
                x=1664525u*x+1013904223u;
                audio[i]=(int32_t)(x&0xffffff00u);
            }
            recorder_frame(audio,50,false,false);
            if (run && (j<=4 || j==12 || j==101 || j==201 || j==203 || j==FRAMES)) {
                pause_recording();
                recorder_frame(audio,90,false,false);
                if (j==FRAMES && run==2) break;
                uint8_t resume=0x1f,out[VALUE_MAX];
                if (j%2) assert(control("REC_ON"));
                else assert(recorder_request(BEAN_A4,&resume,1,out)==1 && !out[0]);
            }
        }
        assert(control("REC_OFF"));
        char path[64];
        only_wav(path,FRAMES*320);
        FIL f;
        UINT n;
        assert(f_open(&f,path,FA_READ)==FR_OK && f_read(&f,run ? actual:baseline,SIZE,&n)==FR_OK);
        assert(n==SIZE && f_close(&f)==FR_OK);
        if (run) assert(!memcmp(baseline,actual,SIZE));
    }
    memset(audio,0,sizeof audio);
    printf("PASS: %s repeated pause/resume and stop while paused match uninterrupted audio byte for byte\n",
           exfat ? "exFAT":"FAT32");
}

static void check_pause_errors(int exfat)
{
    extern void test_disk_cut_after(int successful_writes);
    unsigned cut;
    for (cut=0;cut<32;cut++) {
        test_disk_format(exfat);
        assert(recorder_mount() && control("REC_ON"));
        for (int i=0;i<12;i++) recorder_frame(audio,50,false,false);
        test_disk_cut_after((int)cut);
        uint8_t pause=0x1c,out[VALUE_MAX];
        assert(recorder_request(BEAN_A4,&pause,1,out)==1);
        test_disk_cut_after(-1);
        if (!out[0]) {
            assert(recording_paused && recorder_shutdown());
            char path[64];
            only_wav(path,3840);
            break;
        }
        assert(!recording && !recording_paused && !sd_mounted && sd_error);
        test_disk_restore();
        assert(recorder_mount());
    }
    assert(cut>0 && cut<32);
    printf("PASS: %s no pause ACK at %u failed write boundaries\n",exfat ? "exFAT":"FAT32",cut);
}

static void check_power_cuts(int exfat)
{
    extern void test_disk_cut_after(int successful_writes);
    // Try each disk_write boundary during a real stop, including final
    // header, directory and rename writes. Never touch a real disk.
    unsigned cut;
    for (cut=0;cut<48;cut++) {
        test_disk_format(exfat);
        assert(recorder_mount());
        uint8_t data[IMA_HEADER+IMA_BLOCK]={0},out[VALUE_MAX];
        ima_header(data,321,IMA_BLOCK);
        const char *older="0:/BEAN/1100000000-tf-000001.wav";
        put_file(older,data,sizeof data);
        assert(control("REC_ON"));
        for (int i=0;i<210;i++) recorder_frame(audio,50,false,false);
        assert(recorded_samples==67200);
        test_disk_cut_after((int)cut);
        bool ok=(cut&1) ? control("REC_OFF"):recorder_shutdown();
        test_disk_cut_after(-1);
        if (!ok) assert(!recording && !sd_mounted && sd_error);
        test_disk_restore();
        assert(recorder_mount() && read_wav(older,sizeof data)==321);
        unsigned recovered=0;
        uint8_t next[]={5,1};
        for (;;) {
            size_t n=recorder_request(BEAN_A4,next,2,out);
            if (n==1 && out[0]==1) break;
            assert(n>=33 && n<=37 && out[0]==0);
            next[1]=0;
            out[n]=0;
            char path[64];
            snprintf(path,sizeof path,"0:/BEAN/%.28s",(char *)out+9);
            if (!strcmp(path,older)) continue;
            unsigned count=read_wav(path,get32(out+1));
            assert(count>=128u*IMA_SAMPLES && count<67200u+IMA_SAMPLES);
            if (ok) assert(count==67200u);
            recovered++;
        }
        assert(recovered==1);
        if (ok) break;
    }
    assert(cut>1 && cut<48);
    printf("PASS: %s shutdown at each of %u write boundaries preserves old WAV and last checkpoint\n",
           exfat ? "exFAT":"FAT32",cut);
}

static void check_full_media(void)
{
    uint8_t data[IMA_HEADER+IMA_BLOCK]={0},out[VALUE_MAX];
    const char name[]="1600000000-tf-000001.wav";
    uint8_t get[REQUEST_MAX]={2},del[REQUEST_MAX]={0x12},space=0x2e;
    memcpy(get+7,name,sizeof name-1);
    memcpy(del+1,name,sizeof name-1);
    ima_header(data,321,IMA_BLOCK);
    for (unsigned entries=1;entries<=4;entries+=3) {
        test_disk_format(0);
        assert(recorder_mount());
        for (unsigned i=1;i<=entries;i++) {
            char path[64];
            snprintf(path,sizeof path,"0:/BEAN/1600000000-tf-%06u.wav",i);
            put_file(path,data,sizeof data);
        }
        FIL fill;
        assert(f_open(&fill,"0:/FILL.BIN",FA_CREATE_NEW|FA_WRITE)==FR_OK);
        assert(f_lseek(&fill,55u*1024u*1024u)==FR_OK && f_tell(&fill)<55u*1024u*1024u);
        assert(f_close(&fill)==FR_OK);
        assert(recorder_request(BEAN_A4,&space,1,out)==9 && !get32(out+5));
        // With one entry the header write is short. With four entries the
        // long name needs another directory cluster and f_open is denied.
        assert(!control("REC_ON") && sd_error==FR_DENIED && sd_mounted && !recording);
        assert(recorder_request(BEAN_FILE,get,sizeof name+6,out)==15+sizeof data);
        assert(!out[0] && !memcmp(out+15,data,sizeof data));
        assert(recorder_request(BEAN_A4,del,sizeof name,out)==1 && !out[0]);
        assert(f_unlink("0:/FILL.BIN")==FR_OK);
        assert(control("REC_ON"));
        recorder_frame(audio,80,false,false);
        assert(control("REC_OFF") && !sd_error);
    }
    test_disk_remove();
    assert(recorder_request(BEAN_A4,&space,1,out)==1 && out[0] && !sd_mounted);
    test_disk_restore();
    recorder_service(800);
    recorder_service(900);
    assert(sd_mounted);
    puts("PASS: full data and directory, export, delete, re-record, capacity I/O fault recovery");
}

static void check_segments(int automatic)
{
    test_disk_format(automatic);
    assert(recorder_mount());
    recorder_frame(audio,0,false,false);
    if (!automatic) assert(control("REC_ON"));
    unsigned before=recording_segments;
    // No scaled-down timeout. Encode a real hour (57,600,000 samples).
    for (unsigned i=0;i<180000;i++) recorder_frame(audio,85,automatic,automatic);
    assert(recording && recorded_samples==57600000u && recording_segments==before);
    if (!automatic) {
        uint8_t out[VALUE_MAX], pause=0x1c, resume=0x1f;
        assert(recorder_request(BEAN_A4,&pause,1,out)==1 && !out[0]);
        for (int i=0;i<50;i++) recorder_frame(audio,0,false,false);
        assert(recording_paused && recorded_samples==57600000u && recording_segments==before);
        assert(recorder_request(BEAN_A4,&resume,1,out)==1 && !out[0]);
    }
    for (unsigned i=0;i<SAMPLES;i++) audio[i]=1234*65536;
    recorder_frame(audio,85,automatic,false);
    memset(audio,0,sizeof audio);
    assert(recording && recorded_samples==320 && recording_segments==before+1);
    if (automatic) recorder_frame(audio,0,false,false);
    else assert(control("REC_OFF"));
    assert(!recording && !sd_error);
    uint8_t req[]={5,1},out[VALUE_MAX];
    unsigned files=0;
    for (;;) {
        size_t n=recorder_request(BEAN_A4,req,2,out);
        if (n==1 && out[0]==1) break;
        assert(n>=33 && n<=37 && out[0]==0);
        char path[64];
        out[n]=0;
        snprintf(path,sizeof path,"0:/BEAN/%.28s",(char *)out+9);
        unsigned samples=read_wav(path,get32(out+1));
        if (samples==57600000u) assert(!files);
        else {
            assert(files==1 && samples==(automatic ? 640u:320u));
            FIL f;
            UINT got;
            uint8_t marker[2];
            assert(f_open(&f,path,FA_READ)==FR_OK && f_lseek(&f,IMA_HEADER)==FR_OK);
            assert(f_read(&f,marker,2,&got)==FR_OK && got==2 && f_close(&f)==FR_OK);
            // Step after an hour of silence. The first three FIR taps are
            // -1,20,26. A history reset would incorrectly yield 1234 here.
            Decimator ref={0};
            int32_t zero[3]={0},step[3]={1234*65536,1234*65536,1234*65536};
            decimate3(&ref,zero);
            float frame[DIALOGUE_FRAME];
            for (unsigned j=0;j<DIALOGUE_FRAME;j++) frame[j]=decimate3(&ref,step);
            assert(fabsf(frame[0]-1234.0f*45/32768)<0.0001f);
            Dialogue state;
            dialogue_reset(&state);
            dialogue_process(&state,frame);
            assert(((unsigned)marker[0]+256u*marker[1])==(uint16_t)dialogue_sample(frame[0]));
        }
        req[1]=0;
        assert(++files<=2);
    }
    assert(files==2);
    printf("PASS: full one-hour %s rollover, exact WAV sample counts, no empty file\n",
           automatic ? "automatic":"manual");
}

static void check_watchdog(void)
{
    RestartLog log={0xdeadbeef,99,19};
    assert(power_allow_start(&log,true,false) && !previous_fault && !watchdog_boots);
    for (unsigned i=1;i<=4;i++) {
        log.cause=100+i;
        assert(power_allow_start(&log,true,false)==(i<3));
        assert(previous_fault==100+i && watchdog_boots==(i<3 ? i:3));
    }
    assert(power_allow_start(&log,true,true) && !previous_fault && !log.failures);
    log.cause=7;
    assert(power_allow_start(&log,true,false) && log.failures==1 && previous_fault==7);
    log.failures=0; // 1500 consumed frames
    assert(power_allow_start(&log,true,false) && log.failures==1);
    assert(power_allow_start(&log,false,false) && !watchdog_boots);
    // Exercise diagnostic JSON near maximum counters while the file is open.
    uint8_t out[VALUE_MAX];
    assert(control("REC_ON"));
    BeanHealth health=bean_health;
    BeanPower power=bean_power;
    unsigned recovered=storage_recovered;
    bean_health=(BeanHealth){UINT32_MAX,UINT32_MAX,UINT32_MAX};
    previous_fault=storage_recovered=bean_power.adc_errors=bean_power.dock_changes=UINT32_MAX;
    size_t n=recorder_request(BEAN_STATUS,NULL,0,out);
    assert(n && n<VALUE_MAX && out[n-1]=='}' && out[n]==0);
    assert(strstr((char*)out,"\"dock_seq\":4294967295") && strstr((char*)out,"\"fault\":4294967295"));
    previous_fault=0;
    storage_recovered=recovered;
    bean_health=health;
    bean_power=power;
    assert(control("REC_OFF"));
    puts("PASS: watchdog reset history, reboot limit, brownout, stable run and status packet length");
}

static void check_battery(void)
{
    power_init();
    for (unsigned i=0;i<10;i++) power_inputs(i,(i&1)!=0,3);
    for (unsigned i=0;i<20;i++) power_inputs(9,true,3);
    assert(!bean_power.docked);
    for (unsigned i=10;i<40;i++) power_inputs(i,true,3);
    assert(bean_power.docked && bean_power.dock_changes==1);
    for (unsigned i=0;i<20;i++) power_voltage(4200);
    assert(!bean_power.charge); // STAT1=STAT2=1 alone cannot prove full
    for (unsigned i=40;i<300;i++) power_inputs(i,true,1);
    assert(bean_power.charge==1);
    for (unsigned i=300;i<330;i++) power_inputs(i,true,3);
    for (unsigned i=0;i<15;i++) power_voltage(4180);
    assert(bean_power.full_hint && !bean_power.charge);
    for (unsigned i=330;i<336;i++) power_inputs(i,true,2);
    assert(bean_power.charger_fault && !bean_power.charge);
    for (unsigned i=0;i<4;i++) power_voltage(3300);
    assert(bean_power.critical && !power_can_transfer() && !power_can_write());
    assert(power_release_requested());
    for (unsigned i=336;i<342;i++) power_inputs(i,false,0);
    assert(!bean_power.docked && bean_power.dock_changes==2 && !power_can_transfer());
    for (unsigned i=0;i<3;i++) power_voltage(3600);
    assert(!power_can_transfer());
    for (unsigned i=0;i<3;i++) power_voltage(3700);
    assert(power_can_transfer());
    for (unsigned i=0;i<3;i++) power_voltage(0);
    assert(!bean_power.valid && bean_power.adc_fault && !power_can_transfer());
    test_disk_format(0);
    unsigned writes=test_write_calls;
    assert(!recorder_mount() && !control("REC_ON") && test_write_calls==writes);
    power_voltage(3800);
    power_voltage(3800);
    assert(!recorder_mount() && !power_can_transfer() && test_write_calls==writes);
    power_voltage(3800);
    assert(recorder_mount());
    assert(control("REC_ON"));
    recorder_frame(audio,85,false,false);
    uint8_t pause=0x1c, out[VALUE_MAX];
    assert(recorder_request(BEAN_A4,&pause,1,out)==1 && !out[0]);
    for (unsigned i=0;i<2;i++) power_voltage(3350);
    assert(!bean_power.critical);
    power_voltage(3350);
    assert(bean_power.critical && recorder_shutdown() && !recording && !control("REC_ON"));
    uint8_t req[]={5,1};
    assert(recorder_request(BEAN_A4,req,2,out)>=33 && get32(out+1)==316);
    power_init();
    power_voltage(3800);
    puts("PASS: dock debounce, charger states, invalid ADC, hysteresis, critical save from pause");
}

static void check_adc_guards(void)
{
    unsigned supply;
    assert(power_convert_mv(9432,6000,6600,1000000,0,&supply)==3800 && supply==3300);
    assert(power_convert_mv(10376,6600,6600,1000000,0,&supply)==3800 && supply==3000);
    assert(power_convert_mv(9432,6000,6600,1010000,-8,&supply)==3830);
    assert(!power_convert_mv(9432,0,6600,1000000,0,&supply));
    assert(!power_convert_mv(9432,6000,65535,1000000,0,&supply));
    assert(!power_convert_mv(9432,6000,6600,1000000,101,&supply));
    assert(!power_convert_mv(16383,6000,6600,1000000,0,&supply));
    power_init();
    test_disk_format(0);
    unsigned before=test_write_calls;
    record_toggle=1;
    recorder_frame(audio,95,true,false);
    assert(!recording && !recorder_mount() && !control("REC_ON"));
    assert(!power_can_transfer() && before==test_write_calls);
    power_voltage(3400);
    assert(!recorder_mount() && before==test_write_calls);
    power_voltage(3800);
    assert(recorder_mount());
    uint8_t out[VALUE_MAX],pause=0x1c,resume=0x1f,discard=0x1e;
    for (int paused=0;paused<2;++paused) {
        assert(control("REC_ON"));
        recorder_frame(audio,90,false,false);
        if (paused) assert(recorder_request(BEAN_A4,&pause,1,out)==1 && !out[0]);
        power_voltage(0);
        assert(!power_can_write() && !power_can_transfer() && !control("REC_ON"));
        assert(recorder_request(BEAN_A4,&discard,1,out)==1 && out[0]);
        assert(recorder_request(BEAN_A4,&resume,1,out)==1 && out[0]);
        power_voltage(0);
        recorder_frame(audio,90,false,false);
        assert(recording && !bean_power.adc_fault);
        power_voltage(0);
        recorder_frame(audio,90,false,false);
        assert(!recording && bean_power.adc_fault && !control("REC_ON"));
        before=test_write_calls;
        recorder_service(100);
        assert(before==test_write_calls);
        for (int i=0;i<3;++i) power_voltage(3800);
    }
    assert(control("REC_ON"));
    recorder_frame(audio,90,false,false);
    power_voltage(0);
    power_voltage(3399);
    assert(!power_can_write() && !power_should_stop());
    power_voltage(0);
    recorder_frame(audio,90,false,false);
    assert(bean_power.adc_fault && !recording && !power_can_write());
    power_voltage(3800);
    power_voltage(0);
    power_voltage(3800);
    power_voltage(3800);
    assert(!control("REC_ON") && !power_can_transfer());
    power_voltage(3800);
    assert(power_can_transfer());
    power_voltage(3400);
    power_voltage(0);
    power_voltage(3400);
    assert(bean_power.critical && power_release_requested());
    for (int i=0;i<3;++i) power_voltage(3700);
    assert(power_can_transfer());
    assert(control("REC_ON"));
    recorder_frame(audio,90,false,false);
    for (unsigned f=0;f<35;++f) power_inputs(f,true,1);
    assert(power_external_ready());
    power_inputs(35,true,0);
    assert(!power_can_write() && !power_external_ready());
    for (unsigned f=36;f<40;++f) power_inputs(f,true,0);
    recorder_service(40);
    assert(!recording && bean_power.charger_fault && !control("REC_ON"));
    for (unsigned f=40;f<70;++f) power_inputs(f,true,1);
    assert(power_external_ready() && control("REC_ON"));
    recorder_frame(audio,90,false,false);
    for (unsigned i=0;i<3;++i) power_voltage(3380);
    recorder_frame(audio,90,false,false);
    assert(!recording && bean_power.critical && !power_external_ready());
    assert(!power_release_requested());
    power_inputs(70,true,3);
    assert(power_release_requested());
    power_init();
    for (unsigned i=1;i<=35;++i) power_inputs(i,true,3);
    for (unsigned i=0;i<3;++i) power_voltage(0);
    assert(power_should_stop() && !power_release_requested() && !power_can_write());
    power_inputs(36,false,3);
    assert(power_release_requested());
    power_init();
    power_voltage(3800);
    puts("PASS: VREF trim, zero boot writes, transient and sustained ADC errors, VBUS and fault interlocks");
}

static void check_decimation(void)
{
    int sum=0,magnitude=0;
    for (unsigned i=0;i<=DECIM_HALF;++i) {
        int v=decim_coeff[i]*(i==DECIM_HALF ? 1 : 2);
        sum+=v;
        magnitude+=v<0 ? -v:v;
    }
    assert(sum==32768 && magnitude<65535);
    for (unsigned freq=0;freq<=24000;freq+=100) {
        double h=decim_coeff[DECIM_HALF];
        for (unsigned i=0;i<DECIM_HALF;++i)
            h+=2*decim_coeff[i]*cos(6.283185307179586*freq*(DECIM_HALF-i)/48000.0);
        if (freq<6501) assert(fabs(h/32768-1)<0.006);
        if (freq>=8000) assert(fabs(h/32768)<0.001);
    }
    int32_t triplet[3];
    Decimator d={0};
    const unsigned freqs[]={1000,6000,8000,9000,12000,17000,23000};
    for (size_t f=0;f<sizeof freqs/sizeof freqs[0];++f) {
        double energy=0;
        for (unsigned j=0;j<1600;++j) {
            for (unsigned k=0;k<3;++k)
                triplet[k]=(int32_t)(20000*sin(6.283185307179586*freqs[f]*(3*j+k)/48000))*65536;
            float y=decimate3(&d,triplet);
            if (j>=160) energy+=(double)y*y;
        }
        double rms=sqrt(energy/1440);
        if (freqs[f]<6500) assert(rms>14000 && rms<14200);
        else assert(rms<16);
    }
    for (unsigned i=0;i<3;i++) triplet[i]=INT32_MIN;
    d.primed=false;
    assert(decimate3(&d,triplet)==INT16_MIN);
    for (unsigned i=0;i<3;i++) triplet[i]=INT32_MAX;
    d.primed=false;
    assert(decimate3(&d,triplet)==8388607.0f/256);
    for (int sign=-1;sign<=1;sign+=2) {
        for (unsigned i=0;i<3;i++) triplet[i]=sign*256;
        d.primed=false;
        assert(decimate3(&d,triplet)==sign/256.0f);
    }
    puts("PASS: 48->16 kHz FIR, 24-bit input, -60 dB stop band and wraparound");
}

static void check_list_expiry(int exfat)
{
    test_disk_format(exfat);
    power_init();
    power_voltage(3800);
    assert(recorder_mount());
    for (int i=0;i<2;++i) {
        assert(control("REC_ON"));
        recorder_frame(audio,45,false,false);
        assert(control("REC_OFF"));
    }
    uint8_t list[]={5,1},out[VALUE_MAX],read[REQUEST_MAX]={2};
    size_t n=recorder_request(BEAN_A4,list,2,out);
    assert(n>=33 && n<=37 && !out[0]);
    memcpy(read+7,out+9,n-9);
    assert(control("TIME:1800000000"));
    unsigned writes=test_write_calls;
    // A long download can keep the same directory for many minutes.
    // Reading a block after 120 seconds must extend its life.
    for (unsigned t=1;t<=9000;++t) {
        recorder_frame(audio,45,false,false);
        recorder_service(t);
        if (t==6000) assert(recorder_request(BEAN_FILE,read,n-2,out)>15 && !out[0]);
    }
    list[1]=0;
    assert(recorder_request(BEAN_A4,list,2,out)>=33 && !out[0]);
    // Abandon the listing as on a radio reset. The clock must eventually
    // be persisted, but only after power recovers.
    for (unsigned t=9001;t<18000;++t) {
        recorder_frame(audio,45,false,false);
        recorder_service(t);
    }
    power_voltage(3500);
    recorder_frame(audio,45,false,false);
    recorder_service(18000);
    assert(test_write_calls==writes);
    assert(recorder_request(BEAN_A4,list,2,out)==1 && out[0]==5);
    power_voltage(3800);
    recorder_service(18001);
    assert(test_write_calls>writes);
    BeanClock boot={0};
    time_restore(&boot);
    assert(boot.state==TIME_ESTIMATE && boot.seconds==1800000360);
    list[1]=1;
    assert(recorder_request(BEAN_A4,list,2,out)>=33 && !out[0]);
    list[1]=0;
    assert(recorder_request(BEAN_A4,list,2,out)>=33 && !out[0]);
    assert(recorder_request(BEAN_A4,list,2,out)==1 && out[0]==1);
    printf("PASS: %s long download, abandoned cursor, low power and clock recovery\n",
           exfat ? "exFAT":"FAT32");
}

// Check four consecutive observations at every boundary, with and without
// external power for all four combinations of the two status pins.
static void check_power_matrix(void)
{
    unsigned transitions=0,conversions=0;
    static const unsigned values[]={
        0,1999,2000,3399,3400,3401,3550,3551,3649,3650,4150,4600,4601
    };
    const unsigned N=sizeof values/sizeof values[0];
    for (unsigned ext=0;ext<2;++ext)
    for (unsigned raw=0;raw<4;++raw)
    for (unsigned k=0;k<N*N*N*N;++k) {
        unsigned sel=k,unsafe=0;
        power_init();
        assert(!power_can_write() && !power_can_transfer());
        for (unsigned i=0;i<32;++i) power_inputs(i,ext,raw);
        assert(bean_power.docked==(ext!=0));
        assert(bean_power.charger_fault==(ext && !(raw&1)));
        for (unsigned i=0;i<4;++i) {
            unsigned mv=values[sel%N];
            sel/=N;
            bool ok=mv>3400 && mv<=4600;
            unsafe=ok ? 0:unsafe+1;
            power_voltage(mv);
            if (!ok || (ext && !(raw&1))) assert(!power_can_write() && !power_can_transfer());
            if (unsafe>=3) assert(power_should_stop());
            if (mv<=3550) assert(!power_can_transfer());
            assert(!power_can_transfer() || power_can_write());
            assert(!power_should_stop() || !power_can_write());
            assert(!power_external_ready() || (ext && power_can_write()));
            assert(!bean_power.full_hint);
            ++transitions;
        }
        if (!ext || (raw&1)) {
            for (int i=0;i<3;i++) power_voltage(3650);
            assert(!power_should_stop() && power_can_transfer());
        } else {
            assert(power_should_stop());
        }
    }
    // Ideal quantisation only. This excludes reference tolerance, resistor
    // error, load transients, and ADC offset and gain error.
    for (unsigned cal=6100;cal<=7100;cal+=50)
    for (unsigned refv=3010;refv<=3590;refv+=10)
    for (unsigned mv=2500;mv<=4400;mv+=5) {
        unsigned ref=(cal*3000u+refv/2)/refv;
        unsigned raw=(mv*16383u+refv)/(2*refv),rail;
        unsigned m=power_convert_mv(raw,ref,cal,1000000,0,&rail);
        assert(m<=mv+2 && mv<=m+2 && rail<=refv+1 && refv<=rail+1);
        ++conversions;
    }
    printf("PASS: %u power transitions in %u sequences and %u ideal 14-bit ADC quantisation cases\n",
           transitions,transitions/4,conversions);
    power_init();
    power_voltage(3800);
}

static void check_clock(void)
{
    test_disk_format(0);
    assert(recorder_mount());
    BeanClock c={0};
    time_restore(&c);
    assert(c.state==TIME_UNKNOWN && !time_set(&c,99));
    time_from_name(&c,999999999);
    assert(c.state==TIME_UNKNOWN);
    time_from_name(&c,1600000000);
    assert(c.seconds==1600000000 && c.state==TIME_ESTIMATE);
    time_advance(&c,49);
    time_advance(&c,52);
    assert(c.seconds==1600000002 && c.ticks==1);
    assert(time_set(&c,1700000000) && time_store(&c));
    assert(c.sequence==1 && c.state==TIME_SYNCED && !c.pending);
    time_from_name(&c,1900000000);
    assert(c.seconds==1700000000 && c.state==TIME_SYNCED);
    assert(time_set(&c,1700000000) && !c.pending);
    for (unsigned i=0;i<90000;++i) time_tick(&c);
    assert(c.pending && c.seconds==1700001800 && time_store(&c));
    BeanClock boot={0};
    time_restore(&boot);
    assert(boot.state==TIME_ESTIMATE && boot.seconds==1700001800 && !boot.pending);
    uint8_t broken[16]={'B','T','M','1'};
    assert(f_unlink(time_path(0))==FR_OK);
    put_file(time_path(0),broken,sizeof broken);
    boot=(BeanClock){0};
    time_restore(&boot);
    assert(boot.state==TIME_ESTIMATE && boot.seconds==1700000000 && boot.errors);
    assert(time_set(&boot,1650000000));
    time_restore(&boot);
    assert(boot.state==TIME_SYNCED && boot.seconds==1650000000);
    assert(control("TIME:1700000123"));
    power_voltage(0);
    unsigned before=test_write_calls;
    recorder_service(100);
    assert(before==test_write_calls);
    power_voltage(3800);
    recorder_service(150);
    boot=(BeanClock){0};
    time_restore(&boot);
    assert(boot.seconds==1700000123 && boot.state==TIME_ESTIMATE);
    extern void test_disk_cut_after(int successful_writes);
    assert(time_set(&boot,1700000182) && !boot.pending);
    assert(time_set(&boot,1700000183) && boot.pending);
    unsigned seq=boot.sequence;
    test_disk_cut_after(0);
    assert(!time_store(&boot) && boot.pending && boot.errors && boot.sequence==seq);
    assert(boot.retry_at==1700000243);
    test_disk_restore();
    assert(recorder_mount());
    boot=(BeanClock){0};
    time_restore(&boot);
    assert(boot.seconds==1700000123 && boot.sequence==seq && boot.state==TIME_ESTIMATE);
    assert(time_set(&boot,1699999999) && boot.pending);
    puts("PASS: time checkpoint, interrupted write, damaged slot fallback and phone override");
}

// Integer cycles per frame, sampled at the file rate.
static float dialogue_tone(unsigned hz,float amplitude)
{
    float frame[DIALOGUE_FRAME],energy=0;
    Dialogue state;
    dialogue_reset(&state);
    for (unsigned k=0;k<50;k++) {
        for (unsigned i=0;i<DIALOGUE_FRAME;i++)
            frame[i]=roundf(amplitude*sinf(6.2831853f*hz*i/IMA_RATE));
        dialogue_process(&state,frame);
    }
    for (unsigned i=0;i<DIALOGUE_FRAME;i++) energy+=frame[i]*frame[i];
    return sqrtf(energy/DIALOGUE_FRAME);
}

static void check_dialogue(void)
{
    float weak=dialogue_tone(500,24),strong=dialogue_tone(500,240);
    assert(weak>3500 && strong>weak && strong<2*weak);
    assert(dialogue_tone(500,16)>2600);
    assert(dialogue_tone(500,4)<250);
    assert(dialogue_tone(50,24)<weak/5);
    assert(dialogue_tone(2400,24)>weak*1.1f);
    Dialogue state;
    dialogue_reset(&state);
    float frame[DIALOGUE_FRAME]={0};
    for (unsigned n=0;n<20;n++) {
        for (unsigned i=0;i<DIALOGUE_FRAME;i++) frame[i]=(i&1) ? -16 : 16;
        dialogue_process(&state,frame);
    }
    assert(state.gain>200);
    for (unsigned i=0;i<DIALOGUE_FRAME;i++) frame[i]=(i&1) ? -32768 : 32767;
    dialogue_process(&state,frame);
    for (unsigned i=0;i<DIALOGUE_FRAME;i++)
        assert(isfinite(frame[i]) && fabsf(frame[i])<=24500.0f);
    dialogue_reset(&state);
    memset(frame,0,sizeof frame);
    dialogue_process(&state,frame);
    for (unsigned i=0;i<DIALOGUE_FRAME;i++) assert(dialogue_sample(frame[i])==0);
    puts("PASS: dialogue gain, rumble rejection, presence, overload safety and reset");
}

int main(int argc, char **argv)
{
    power_init();
    power_voltage(3800);
    check_green_light();
    check_charge_light();
    check_provisioning();
    check_recovery(0);
    check_recovery(1);
    check_pause_cut(0);
    check_pause_cut(1);
    check_pause_audio(0);
    check_pause_audio(1);
    check_pause_errors(0);
    check_pause_errors(1);
    check_power_cuts(0);
    check_power_cuts(1);
    check_full_media();
    check_segments(0);
    check_segments(1);
    check_watchdog();
    check_battery();
    check_adc_guards();
    check_power_matrix();
    check_decimation();
    check_dialogue();
    check_clock();
    check_list_expiry(0);
    check_list_expiry(1);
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
    unsigned discarded=voice_discarded;
    for (unsigned frame=0; frame<300; ++frame) {
        for (unsigned i=0; i<SAMPLES; ++i) {
            double t=6.28318530718*((frame%50)*SAMPLES+i)/48000.0;
            double chord=sin(220*t)+sin(275*t)+sin(330*t);
            audio[i]=(int32_t)(55000*chord)*256;
        }
        bool on=process_frame(audio);
        recorder_frame(audio,level_db,on,vad_result==1);
        assert(level_db>THRESHOLD_DB && vad_result!=1);
        assert(on == (frame+1 < TIMEOUT_MS/FRAME_MS));
        assert(recording==on && !sd_error);
    }
    assert(recorded_samples==80000 && voice_discarded==discarded+1);
    assert(recorder_mount());
    uint8_t req[REQUEST_MAX]={1}, reply[VALUE_MAX];
    assert(recorder_request(BEAN_FILE,req,7,reply)==15 && reply[0]==1);
    assert_no_captures();
    puts("PASS: 6 s sustained chord, one rejection at 5 s, no WAV or TMP after remount");
    check_auto_timeouts();
    check_saved_settings(0);
    check_saved_settings(1);
    check_adjustable_window();
    check_key_takeover();
    check_voice_files(0);
    check_voice_files(1);
    check_dock_recording(0);
    check_dock_recording(1);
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
