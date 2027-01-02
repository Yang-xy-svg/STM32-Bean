#include <math.h>
#include "recorder.h"
#include "power.h"
#include "../main/power_policy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

static uint8_t out[VALUE_MAX+1];
static int32_t samples[960];

static void check_power_policy(void)
{
    LinkPolicy policy;
    // Also exercise uptime beyond a 32-bit microsecond timer.
    const int64_t start = 9000000000LL;
    assert(a4_poll_ms(start,start,false)==250);
    assert(a4_poll_ms(start+6000000,start,false)==700);
    assert(a4_poll_ms(start+6000000,start,true)==250);
    assert(a4_poll_ms(start+6100000,start+6000000,false)==250);
    policy_begin(&policy, start);
    assert(policy_request(&policy, start+5999999, 24, 0)==LINK_WAIT);
    assert(policy_request(&policy, start+6000000, 24, 0)==LINK_IDLE);
    // Phone ignored the request. No idle negotiation loop.
    assert(policy_request(&policy, start+9000000, 24, 0)==LINK_WAIT);

    int64_t download = start+10000000;
    policy_chunk(&policy, download);
    assert(policy_request(&policy, download+500000, 84, 1)==LINK_WAIT);
    policy_chunk(&policy, download+800000);
    assert(policy_request(&policy, download+1500000, 84, 1)==LINK_FAST);
    policy_chunk(&policy, download+1800000);
    assert(policy_request(&policy, download+3000000, 84, 1)==LINK_WAIT);
    assert(policy_request(&policy, download+5000000, 24, 0)==LINK_WAIT);
    assert(policy_request(&policy, download+7800000, 24, 0)==LINK_IDLE);

    // Android already raised priority, then the user disconnected.
    policy_chunk(&policy, download+9000000);
    assert(policy_request(&policy, download+10100000, 12, 0)==LINK_WAIT);
    policy_begin(&policy, download+11000000);
    assert(policy_request(&policy, download+12000000, 24, 0)==LINK_WAIT);
    assert(policy_request(&policy, download+17000000, 84, 1)==LINK_WAIT);
    assert(STATUS_IDLE_MS < 2000 && STATUS_RECORD_MS <= 500);
}

static bool command(const char *s)
{
    assert(recorder_request(BEAN_CONTROL, (const uint8_t *)s, strlen(s), out)==1);
    return !out[0];
}

static void check_status(const char *match)
{
    size_t n = recorder_request(BEAN_STATUS, NULL, 0, out);
    assert(n && n <= VALUE_MAX);
    out[n] = 0;
    assert(strstr((char *)out, match));
}

static void check_auto_controls(void)
{
    assert(command("VAD_DB:75"));
    recorder_frame(samples,80,true,false);
    assert(recording && recorded_samples==320);
    check_status("\"record\":\"ON\"");
    assert(command("REC_OFF"));
    recorder_frame(samples,80,true,false);
    assert(!recording);
    recorder_frame(samples,40,false,false);
    recorder_frame(samples,80,true,false);
    assert(recording);
    record_toggle=1;
    recorder_frame(samples,80,true,false);
    recorder_frame(samples,80,true,false);
    assert(!recording);
    recorder_frame(samples,40,false,false);
    recorder_frame(samples,80,true,false);
    assert(recording && command("REC_ON"));
    recorder_frame(samples,40,false,false);
    assert(recording && recorded_samples==640);
    assert(command("REC_OFF"));
    record_toggle=1; // manual start takes priority on the trigger frame
    recorder_frame(samples,80,true,false);
    recorder_frame(samples,40,false,false);
    assert(recording && command("REC_OFF"));
    recorder_frame(samples,80,true,false);
    assert(recording);
    recorder_overrun(1);
    recorder_frame(samples,80,true,false);
    assert(!recording && sd_error==100);
    recorder_frame(samples,40,false,false);
    check_status("\"record\":\"OFF\"");
}

static void check_frames(void)
{
    Decoder d = {0};
    uint8_t raw[PACKET_MAX] = {0};
    assert(bean_crc((const uint8_t *)"123456789", 9) == 0xcbf43926u);
    uint8_t slot[BEAN_SLOT]={0};
    assert(!valid_slot(slot,false));
    seal(slot,BEAN_A4,1,REQUEST_MAX);
    assert(valid_slot(slot,false) && !valid_slot(slot,true));
    slot[HEADER_SIZE]^=1;
    assert(!valid_slot(slot,false));
    seal(slot,BEAN_FILE|BEAN_REPLY,2,VALUE_MAX);
    assert(valid_slot(slot,true) && !valid_slot(slot,false));
    slot[5]=0xff;
    assert(!valid_slot(slot,true));
    for (unsigned size=0; size<=VALUE_MAX; size++) {
        size_t len = seal(raw, BEAN_FILE|BEAN_REPLY, 222, size);
        assert(len == size+OVERHEAD);
        assert(!feed(&d, 0x23) && !feed(&d, 0xb5));
        for (size_t i=0; i<len; i++) assert(feed(&d,raw[i]) == (i+1==len));
        assert(!memcmp(d.raw,raw,len));
        raw[len-1] ^= 1;
        for (size_t i=0; i<len; i++) assert(!feed(&d,raw[i]));
    }
    seal(raw, BEAN_CONTROL, 0, 88);
    for (size_t i=0; i<HEADER_SIZE; i++) assert(!feed(&d,raw[i]));
    assert(!d.used);
}

// The optional Java test sends the Android client's actual FFF5 requests.
static void serve(void)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    int n;
    uint8_t buf[REQUEST_MAX];
    while ((n=getchar()) != EOF) {
        assert(n<=REQUEST_MAX && fread(buf,1,n,stdin)==(size_t)n);
        size_t len = recorder_request(BEAN_FILE,buf,n,out);
        putchar((int)(len>>8));
        putchar((int)(len&255));
        assert(fwrite(out,1,len,stdout)==len);
        fflush(stdout);
    }
}

int main(int argc, char **argv)
{
    power_init();
    power_voltage(3800);
    extern void check_transport(void);
    check_transport();
    check_power_policy();
    check_frames();
    assert(!command("TIME:4294967296"));
    assert(!command("VAD_DB:29") && !command("VAD_DB:101") && !command("VAD_DB:7x"));
    assert(!command("REC_ON\n") && !command("POWER_OFF") && !command("WIFI_ON"));
    assert(command("TIME:1800000000") && command("VAD_DB:100"));
    check_status("\"vad_db\":100");
    extern void test_disk_format(int exfat);
    extern void test_disk_remove(void);
    extern void check_a4(void);
    test_disk_remove();
    assert(!recorder_mount() && !command("REC_ON"));
    assert(!command("VAD_DB:60") && threshold_db==100);
    check_status("\"sdcard\":\"NONE\"");
    recorder_frame(samples,105,true,false);
    assert(!recording && sd_error);
    recorder_frame(samples,42,false,false);
    for (int exfat=0; exfat<=1; ++exfat) {
        test_disk_format(exfat);
        assert(recorder_mount());
        check_a4();
        check_status("\"sdcard\":\"MOUNTED\"");
        uint8_t req[REQUEST_MAX]={1,0xee,0xab};
        assert(recorder_request(BEAN_FILE,req,7,out)==15 && out[0]==1);
        assert(command("REC_ON"));
        check_status("\"record\":\"ON\"");
        assert(recorder_request(BEAN_FILE,req,7,out)==3 && out[0]==2);
        for (int j=0;j<300;j++) {
            for (int i=0;i<960;i++)
                samples[i]=(int)(8000*sin(6.28318530718*440*(j*960+i)/48000))*65536;
            recorder_frame(samples,65,true,false);
        }
        check_status("\"record_sec\":6");
        assert(command("REC_ON") && command("REC_OFF"));
        check_status("\"record\":\"OFF\"");
        check_status("\"sound_db\":65");
        assert(recorder_mount());
        size_t n=recorder_request(BEAN_FILE,req,7,out);
        unsigned total=60+((96000+504)/505)*256;
        assert(n>15 && !out[0] && get32(out+7)==total && out[1]==0xee && out[2]==0xab);
        memcpy(req+7,out+15,n-15);
        size_t len=n-8;
        assert(recorder_request(BEAN_FILE,req,len,out)==15 && out[0]==1);
        req[0]=2;
        FILE *wav=fopen("test-ima.wav","wb");
        assert(wav);
        for (unsigned pos=0;pos<total;) {
            put32(req+3,pos);
            size_t size=recorder_request(BEAN_FILE,req,len,out);
            assert(size>15 && out[0]==0 && get32(out+3)==pos && get32(out+7)==total);
            assert(get32(out+11)==bean_crc(out+15,size-15));
            if (!pos) {
                assert(!memcmp(out+15,"RIFF",4) && get32(out+19)==total-8);
                assert(get32(out+35)==0x10011 && get32(out+39)==16000);
                assert(get32(out+63)==96000 && get32(out+71)==total-60);
            }
            assert(fwrite(out+15,1,size-15,wav)==size-15);
            pos+=(unsigned)size-15;
        }
        fclose(wav);
        put32(req+3,total-1);
        assert(recorder_request(BEAN_FILE,req,len,out)==16 && !out[0]);
        put32(req+3,total);
        assert(recorder_request(BEAN_FILE,req,len,out)==3 && out[0]==5);
        if (exfat && argc==2 && !strcmp(argv[1],"serve")) serve();
        if (exfat && argc==2 && !strcmp(argv[1],"sync")) {
#ifdef _WIN32
            _setmode(_fileno(stdin), _O_BINARY);
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            extern void serve_sync(void);
            serve_sync();
        }
        record_toggle=1;
        recorder_frame(samples,42,false,false);
        assert(recording);
        record_toggle=1;
        recorder_frame(samples,42,false,false);
        assert(!recording);
        req[0]=1; put32(req+3,0);
        assert(recorder_request(BEAN_FILE,req,len,out)>15 && get32(out+7)==316);
        req[8]='/';
        assert(!valid_request(req,len));
        check_auto_controls();
        assert(command("REC_ON"));
        test_disk_remove();
        for (int i=0;i<12;i++) recorder_frame(samples,42,false,false);
        assert(!sd_mounted && sd_error && !recording);
    }
    if (argc==1) puts("PASS: BLE policy, SPI slot CRC, FAT32/exFAT, ADPCM, 6s, remount, auto/manual controls, overrun, multi-file, readback, media loss");
    return 0;
}
