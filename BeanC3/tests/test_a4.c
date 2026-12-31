#include "../main/a4.h"
#include "../main/bridge.h"
#include "../main/ble_profile.h"
#include "recorder.h"
#include "power.h"
#include "bean_wav.h"
#include "ff.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

bool a4_set_name(const uint8_t *p,size_t n) { return a4_valid_name(p,n); }
static bool ap_on, connected, simulate_drop, pipe_client;
static unsigned agntora_ap_requests;
static uint8_t wire[65536], incoming[12];
static size_t wire_used, remaining;

bool a4_ap(bool enable) { ap_on=enable; return !enable; }
bool a4_agntora_ap(void) { ++agntora_ap_requests; ap_on=true; return true; }
bool a4_ap_active(void) { return ap_on; }
unsigned a4_session_ap(uint8_t *key)
{
    memset(key,'a',SYNC_KEY_LEN);
    ap_on=true;
    return 38231;
}
bool a4_tcp_ready(void) { return connected || !ap_on; }
int a4_send_tcp(const uint8_t *p,size_t n)
{
    if (simulate_drop) { simulate_drop=false; return -1; }
    if (n>37) n=37;
    if (pipe_client) {
        assert(fwrite(p,1,n,stdout)==n);
        fflush(stdout);
    } else {
        assert(wire_used+n<=sizeof wire);
        memcpy(wire+wire_used,p,n);
        wire_used+=n;
    }
    return (int)n;
}
int a4_recv_tcp(uint8_t *p,size_t n)
{
    if (pipe_client) return fread(p,1,n,stdin)==n ? (int)n:-1;
    if (n>remaining) return 0;
    if (n>3) n=3;
    memcpy(p,incoming,n);
    remaining-=n;
    memmove(incoming,incoming+n,remaining);
    return (int)n;
}
static unsigned tcp_stops;
void a4_stop_tcp(void) { ++tcp_stops; }

static A4 a;
static int32_t audio[960];
static bool cmd(unsigned op,const void *data,size_t n)
{
    uint8_t p[100]={255,85,170,(uint8_t)n,(uint8_t)op};
    if (n) memcpy(p+5,data,n);
    return a4_write(&a,p,n+5);
}

static void ack(unsigned op)
{
    assert(a.used>=5 && !memcmp(a.bytes,"\xff\x55\xaa",3) && a.bytes[4]==op);
    a4_reply_sent(&a);
}

static void control(unsigned op)
{
    assert(cmd(op,NULL,0));
    ack(op);
}

static void check_names_and_framing(void)
{
    uint8_t chinese[51];
    for (unsigned i=0;i<sizeof chinese;i+=3) memcpy(chinese+i,"\xe5\xbd\x95",3);
    assert(cmd(0xf6,chinese,48)); ack(0xf6);
    assert(a4_advertised_len(chinese,48)==21);
    assert(!cmd(0xf6,chinese,51) && !cmd(0xf6,chinese,47));
    assert(!cmd(0xf6,"\xc0\x80",2) && !cmd(0xf6,"\xed\xa0\x80",3));
    assert(!cmd(0xf6,"\xf4\x90\x80\x80",4) && !cmd(0xf6,"a\0b",3));
    assert(!cmd(0xf6,"0123456789abcdefg",17));
    uint8_t longest[64];
    for (unsigned i=0;i<sizeof longest;i+=4) memcpy(longest+i,"\xf0\x9f\x8e\x99",4);
    assert(cmd(0xf6,longest,sizeof longest)); ack(0xf6);
    assert(a4_advertised_len(longest,sizeof longest)==20);
    uint8_t listing[]={255,85,170,0,5,0};
    for (unsigned split=1;split<6;split++) {
        A4Input in={0};
        assert(a4_input(&a,&in,listing,split,10)==(split==5 ? 1:0));
        assert(a4_input(&a,&in,listing+split,6-split,20)==(split==5 ? 0:1));
        a4_step(&a); ack(0x2f);
        assert(!a.listing && !in.len);
    }
}

static void check_routes(void)
{
    const uint8_t svc[]={BEAN_NUS_UUID(1)},rx[]={BEAN_NUS_UUID(2)},tx[]={BEAN_NUS_UUID(3)};
    const uint8_t canonical[]={0x6e,0x40,0,1,0xb5,0xa3,0xf3,0x93,
                               0xe0,0xa9,0xe5,0x0e,0x24,0xdc,0xca,0x9e};
    assert(sizeof svc==16 && sizeof rx==16 && sizeof tx==16);
    for (unsigned j=0;j<16;j++) {
        assert(svc[j]==canonical[15-j]);
        assert(rx[j]==(j==12 ? 2:svc[j]) && tx[j]==(j==12 ? 3:svc[j]));
    }
    for (unsigned i=0;i<2;i++) {
        uint8_t first=i ? CHANNEL_NUS:CHANNEL_FFF;
        uint8_t other=i ? CHANNEL_FFF:CHANNEL_NUS;
        BleRoute r={0};
        assert(!route_accept(&r,first));
        assert(!route_subscribe(&r,other,true) && !route_accept(&r,first));
        assert(!route_subscribe(&r,first,true) && route_accept(&r,first));
        r.fragment=first;
        assert(!route_accept(&r,other) && route_accept(&r,first));
        r.fragment=0;
        r.active=first;
        assert(!route_accept(&r,other) && route_accept(&r,first));
        assert(!route_subscribe(&r,other,false) && r.active==first);
        assert(!route_subscribe(&r,other,true) && r.active==first);
        assert(route_subscribe(&r,first,false) && !r.active && route_accept(&r,other));
        r.fragment=other;
        assert(route_subscribe(&r,other,false) && !r.fragment && !r.subscribed);
    }
}

static void check_agntora(const char *path,const uint8_t *wav,size_t size)
{
    check_routes();
    a.agntora=true;
    unsigned opened=agntora_ap_requests;
    control(0x21);
    assert(a.bytes[5]==1 && agntora_ap_requests==opened+1);
    control(0x23);
    assert(!ap_on);
    uint8_t start[]={255,85,170,2,0,8,0};
    uint8_t resume[31];
    memcpy(resume,path,27);
    for (int split=1;split<=7;split++) {
        A4Input in={0};
        assert(cmd(7,path,27)); ack(0x2d);
        assert(a4_input(&a,&in,start,split,100)==(split>=6 ? 1:0));
        if (split<7) assert(a4_input(&a,&in,start+split,7-split,200)==(split==6 ? 0:1));
        assert(a.sending && !in.len);
        a4_step(&a);
        assert(a.used==480 && !memcmp(a.bytes,wav,480));
        control(0x48);
    }
    assert(cmd(7,path,27)); ack(0x2d);
    start[6]=1;
    assert(!a4_write(&a,start,sizeof start) && !a.sending);
    start[6]=0;
    assert(!cmd(8,"../",3) && !a.prepared && !cmd(8,NULL,0));
    const uint32_t offsets[]={0,1,259,480,8193,(uint32_t)size-1,(uint32_t)size,0xffffffffu};
    for (unsigned i=0;i<sizeof offsets/sizeof *offsets;i++) {
        unsigned pos=offsets[i];
        for (int k=0;k<4;k++) resume[27+k]=(uint8_t)(pos>>(24-8*k));
        assert(cmd(8,resume,sizeof resume));
        if (pos>=size) {
            ack(8); assert(a.bytes[5]==1 && !a.prepared && !cmd(8,NULL,0));
            continue;
        }
        ack(0x2d);
        assert(!memcmp(a.bytes+5,"\x00\x00\x20\x3c",4) && a.offset==pos);
        assert(a4_write(&a,start,sizeof start));
        while (pos<size) {
            a4_step(&a);
            assert(a.used && a.used<=size-pos && !memcmp(a.bytes,wav+pos,a.used));
            pos+=a.used;
            a.used=0;
        }
        a4_step(&a); ack(9);
    }
    memset(resume+27,0,4);
    for (int i=0;i<3;i++) power_voltage(3500);
    assert(cmd(8,resume,sizeof resume)); ack(0x0b); assert(!a.prepared);
    for (int i=0;i<3;i++) power_voltage(3800);
    a.agntora=false;
    fprintf(stderr,"PASS Agntora: NUS UUIDs, CCCD routing, AP selection, START splits, resume byte match, stale offset, low power\n");
}

static void check_preemption(const char *path)
{
    // A device which has no reading must not claim a low battery.
    power_init();
    assert(cmd(7,path,27)); ack(7); assert(a.bytes[5]==1);
    // Transfer admission and status use the real A4 to SPI to power path.
    for (unsigned i=0;i<3;i++) power_voltage(3500);
    assert(cmd(7,path,27)); ack(0x0b);
    assert(!a.prepared);
    assert(cmd(0x21,NULL,0)); ack(0x0b);
    assert(!cmd(0x43,"../",3) && !cmd(0x46,"X",1));
    for (unsigned i=0;i<3;i++) power_voltage(3800);
    assert(cmd(7,path,27)); ack(0x2d);
    for (unsigned i=0;i<3;i++) power_voltage(3500);
    assert(cmd(8,NULL,0)); ack(0x0b);
    assert(!a.sending && !a.prepared);
    for (unsigned i=0;i<3;i++) power_voltage(3800);
    assert(cmd(7,path,27)); ack(0x2d);
    assert(cmd(8,NULL,0));
    a4_step(&a);
    assert(a.used==480 && a.offset==480);
    a.used=0;
    recorder_frame(audio,35,false,false);
    recorder_frame(audio,85,true,false);
    assert(recording);
    a4_step(&a);
    assert(a.disconnect && !a.used && !a.sending && !a.prepared);
    a4_poll(&a);
    assert(!a.used && !cmd(0x1a,NULL,0)); // no command bytes inside the WAV
    memset(&a,0,sizeof a); // reconnect
    control(0x1e);
    recorder_frame(audio,35,false,false);
    assert(cmd(7,path,27)); ack(0x2d);
    assert(cmd(8,NULL,0)); a4_step(&a);
    a.used=0;
    for (unsigned i=0;i<3;i++) power_voltage(3500);
    a4_step(&a);
    assert(a.disconnect && !a.used && !a.sending);
    memset(&a,0,sizeof a);
    for (unsigned i=0;i<3;i++) power_voltage(3800);
    assert(cmd(0x43,path,27)); a4_step(&a);
    assert(a.used==480); a.used=0;
    recorder_frame(audio,85,true,false);
    a4_step(&a);
    assert(a.ending && a.used==17 && !memcmp(a.bytes,"sendfile failure!",17));
    a.used=0; a4_step(&a);
    assert(!a.wifi && !a.sending);
    control(0x1e); recorder_frame(audio,35,false,false);
    // Remote record takes priority even with bytes awaiting delivery.
    assert(cmd(7,path,27)); ack(0x2d);
    assert(cmd(8,NULL,0)); a4_step(&a);
    assert(a.used==480);
    a.sent=17;
    assert(!cmd(0x1b,"X",1) && !recording && a.sending);
    assert(cmd(0x1b,NULL,0) && recording && a.disconnect && !a.used && !a.sending);
    memset(&a,0,sizeof a);
    control(0x1e);
    assert(cmd(0x43,path,27)); a4_step(&a);
    control(0x1b);
    assert(recording && !a.sending && !a.wifi && !a.disconnect);
    control(0x1e);
    assert(cmd(5,NULL,0)); a4_step(&a);
    assert(a.listing && a.used>20);
    a.sent=20;
    assert(cmd(0x1b,NULL,0) && recording && a.disconnect && !a.used && !a.listing);
    memset(&a,0,sizeof a);
    control(0x1e);
    assert(cmd(5,NULL,0));
    control(0x1b);
    assert(recording && !a.listing && !a.disconnect);
    control(0x1e);
}

static void key_press(unsigned frames)
{
    for (unsigned i=0;i<frames;i++) assert(!recorder_key(true));
    for (int i=0;i<3;i++) assert(!recorder_key(false));
}

static void check_key_queue(void)
{
    memset(&a,0,sizeof a);
    a4_poll(&a);
    assert(!a.used);
    key_press(4); recorder_frame(audio,40,false,false);
    key_press(4); recorder_frame(audio,40,false,false);
    assert(!recording);
    a4_poll(&a); ack(0x1b);
    a4_poll(&a); ack(0x1d);
    char name[28]={0};
    memcpy(name,a.bytes+10,27);
    assert(cmd(0x12,name,27)); ack(0x12);
    // Opt-in gesture firmware uses the same public 45 packets.
    uint8_t bind[]={0x30,0xa4,1},out[VALUE_MAX];
    assert(bridge_a4(bind,sizeof bind,out)==3 && !out[1]);
    key_press(40);
    a4_poll(&a); ack(0x45); assert(a.bytes[5]==1);
    a4_poll(&a); ack(0x45); assert(a.bytes[5]==2);
    key_press(4); key_press(4);
    a4_poll(&a); ack(0x45); assert(a.bytes[5]==3 && !record_toggle);
    key_press(80); // the session expires mid gesture, never toggle
    assert(!record_toggle);
    bind[1]=0xa5;
    assert(bridge_a4(bind,sizeof bind,out)==3 && !out[1]);
    key_press(4); key_press(4);
    a4_poll(&a); ack(0x45); assert(a.bytes[5]==3 && !record_toggle);
    for (unsigned i=0;i<80;i++) recorder_key(false);
    key_press(4);
    assert(record_toggle);
    recorder_frame(audio,40,false,false);
    control(0x1e);
}

static void check_pause_sync_failure(void)
{
    extern void test_disk_fail_next_sync(void);
    // Reject 1C even when the data writes succeeded and only CTRL_SYNC failed.
    control(0x1b);
    recorder_frame(audio,55,false,false);
    test_disk_fail_next_sync();
    assert(!cmd(0x1c,NULL,0) && !a.used && !recording_paused);
    assert(sd_error==FR_DISK_ERR && !recording && !sd_mounted);
    assert(recorder_mount());
    control(0x1a);
    assert(a.bytes[5]==0);
    // This RAM disk retained all writes. Real hardware may not have done so.
    assert(cmd(5,NULL,0)); a4_step(&a); ack(5);
    char path[28]={0};
    memcpy(path,a.bytes+5,27);
    a4_step(&a); ack(0x2f);
    assert(cmd(7,path,27)); ack(0x2d);
    assert(cmd(8,NULL,0)); a4_step(&a);
    assert(a.used==316 && get32(a.bytes+48)==320);
    a.used=0; a4_step(&a); ack(9);
    assert(cmd(0x12,path,27)); ack(0x12);
    fprintf(stderr,"PASS A4: failed CTRL_SYNC suppresses pause ACK, status idle after remount, 320-sample readback\n");
}

static void check_damaged_audio(void)
{
    // Real FatFs and bridge. Corruption happens before SPI computes its CRC.
    char path[32]="0:/1600000000-tf-901234.wav";
    const char *disk="0:/BEAN/1600000000-tf-901234.wav";
    uint8_t data[IMA_HEADER+4*IMA_BLOCK]={0};
    for (int fault=0;fault<5;fault++) {
        memset(data,0,sizeof data);
        ima_header(data,4*IMA_SAMPLES,sizeof data-IMA_HEADER);
        if (fault==0) put32(data+48,3*IMA_SAMPLES);
        if (fault==1) data[4]^=1;
        if (fault==2) data[IMA_HEADER+2]=89;
        if (fault==3) data[IMA_HEADER+2*IMA_BLOCK+2]=89;
        if (fault==4) data[IMA_HEADER+2*IMA_BLOCK+3]=1;
        FIL f;
        UINT n;
        assert(f_open(&f,disk,FA_CREATE_NEW|FA_WRITE)==FR_OK);
        assert(f_write(&f,data,sizeof data,&n)==FR_OK && n==sizeof data);
        assert(f_close(&f)==FR_OK);
        if (fault<2) {
            assert(cmd(5,NULL,0)); a4_step(&a); ack(0x2f);
        }
        if (fault<3) {
            assert(cmd(7,path,27)); ack(7);
            assert(a.bytes[5]==1 && !a.prepared && !cmd(8,NULL,0));
            unsigned before=tcp_stops;
            assert(cmd(0x43,path,27)); ack(0x43);
            assert(tcp_stops==before+1 && !a.sending);
        } else {
            assert(cmd(7,path,27)); ack(0x2d);
            assert(cmd(8,NULL,0)); a4_step(&a);
            assert(a.used==480 && a.sending);
            a.used=0; a4_step(&a);
            assert(a.disconnect && !a.used && !a.sending);
            memset(&a,0,sizeof a);
            put32((uint8_t *)path+27,sizeof data);
            unsigned before=tcp_stops;
            assert(!cmd(0x46,path,31) && tcp_stops==before+1);
            put32((uint8_t *)path+27,IMA_HEADER+2*IMA_BLOCK+(fault==3 ? 2:3));
            assert(cmd(0x46,path,31)); a4_step(&a);
            assert(a.ending && a.used==17 && !memcmp(a.bytes,"sendfile failure!",17));
            a.used=0; a4_step(&a);
            assert(!a.sending && !a.wifi);
        }
        assert(f_stat(disk,NULL)==FR_OK); // validation never deletes the original
        assert(cmd(0x12,path,27)); ack(0x12);
    }
    fprintf(stderr,"PASS A4: bad RIFF/fact, invalid first and middle block, BLE abort and TCP offsets\n");
}

static int64_t now;

static void tick_sync(void)
{
    unsigned wait=a4_sync_tick(&a,now);
    now+=wait*1000;
}

static void expect_sync(unsigned status)
{
    ack(0xe0);
    assert(a.bytes[5]==status);
}

static void until_phase(SyncPhase phase)
{
    for (unsigned i=0;i<4096 && a.sync.phase!=phase;i++) tick_sync();
    assert(a.sync.phase==phase);
}

static void begin_sync(uint8_t mode)
{
    assert(cmd(0xe0,&mode,1));
    expect_sync(1);
    tick_sync();
}

static void check_wifi_status(bool enabled)
{
    uint8_t json[VALUE_MAX+1];
    size_t n=bridge_status(json);
    assert(n && n<=VALUE_MAX && json[n-1]=='}');
    json[n]=0;
    assert(strstr((char *)json,enabled ? "\"wifi_state\":\"ON\"," : "\"wifi_state\":\"OFF\","));
    assert(strlen((char *)json)==n && strstr((char *)json,"\"sound_db\":"));
}

static void check_sync(void)
{
    power_init(); power_voltage(3800);
    assert(!cmd(0xe0,"\x03",1));
    begin_sync(2); expect_sync(4); assert(!ap_on);
    begin_sync(1);
    assert(!a.used && !ap_on && a.sync.phase==SYNC_ARMED);
    control(0x1b);
    for (unsigned i=1;i<=5;i++) power_inputs(i,true,1);
    recorder_frame(audio,55,false,false);
    tick_sync(); assert(!a.used && !ap_on);
    control(0x1d);
    control(0x1b);
    for (int i=0;i<5;i++) recorder_frame(audio,55,false,false);
    control(0x1d);
    tick_sync(); expect_sync(2);
    assert(ap_on && a.sync.phase==SYNC_CONNECT);
    check_wifi_status(true);
    assert(!cmd(5,NULL,0) && !cmd(0x12,"0:/x",4));
    for (unsigned i=6;i<=10;i++) power_inputs(i,false,0);
    now+=300000;
    tick_sync(); expect_sync(9); assert(!ap_on);
    check_wifi_status(false);
    begin_sync(2); expect_sync(2);
    now+=46000000;
    tick_sync(); expect_sync(6); assert(!ap_on);
    begin_sync(2); expect_sync(2);
    control(0x1b); assert(!ap_on && a.sync.phase==SYNC_OFF);
    tick_sync(); expect_sync(5);
    control(0x1e);
    begin_sync(2); expect_sync(2);
    recorder_frame(audio,35,false,false);
    recorder_frame(audio,105,true,false);
    assert(recording);
    now+=300000;
    tick_sync(); expect_sync(5);
    assert(!ap_on && recording);
    control(0x1e);
    recorder_frame(audio,35,false,false);
    begin_sync(2); expect_sync(2);
    connected=true;
    until_phase(SYNC_ACK);
    now+=11000000;
    tick_sync(); expect_sync(3);
    for (int i=0;i<3;i++) {
        simulate_drop=true;
        tick_sync(); expect_sync(i==2 ? 6:3);
    }
    assert(!ap_on && a.sync.phase==SYNC_OFF);
    begin_sync(2); expect_sync(2);
    wire_used=0;
    until_phase(SYNC_ACK);
    memcpy(incoming,"ACK1",4); put32(incoming+4,1);
    put32(incoming+8,a.sync.crc^1); remaining=12;
    until_phase(SYNC_CONNECT); expect_sync(3);
    assert(!a.sync.seq);
    char names[2][32]={{0}};
    wire_used=0;
    for (unsigned count=1;count<=2;count++) {
        until_phase(SYNC_ACK);
        uint32_t size=get32(wire+8);
        assert(!memcmp(wire,"A4S1",4) && get32(wire+4)==count);
        assert(size==wire_used-48 && bean_wav_header_ok(wire+44,size,size));
        uint32_t crc=bean_crc(wire+44,size);
        assert(crc==get32(wire+44+size));
        memcpy(names[count-1],"0:/",3);
        memcpy(names[count-1]+3,wire+12,24);
        memcpy(incoming,"ACK1",4); put32(incoming+4,count); put32(incoming+8,crc);
        remaining=12;
        wire_used=0;
        while (remaining) tick_sync();
        assert(a.sync.seq==count);
    }
    assert(a.sync.phase==SYNC_FINAL && wire_used==8 && !memcmp(wire,"END1",4));
    memcpy(incoming,wire,8); remaining=8;
    until_phase(SYNC_OFF); expect_sync(4);
    assert(!ap_on && get32(a.bytes+6)==2 && strcmp(names[0],names[1]));
    // 07 reserved but 08 never sent. Preserve its pending reply, then
    // supersede it with E0 and prevent a delayed 08 starving dock sync.
    assert(cmd(7,names[0],27) && a.prepared);
    assert(!cmd(0xe0,"\x01",1));
    ack(0x2d);
    begin_sync(1);
    assert(!a.prepared && !cmd(7,names[0],27) && !cmd(8,NULL,0));
    assert(!cmd(0x21,NULL,0));
    for (unsigned i=11;i<=15;++i) power_inputs(i,true,1);
    for (int i=0;i<3;++i) power_voltage(3500);
    tick_sync();
    assert(a.sync.phase==SYNC_ARMED && !a.used && !ap_on);
    for (int i=0;i<3;++i) power_voltage(3800);
    tick_sync(); expect_sync(2);
    assert(!a.prepared && ap_on);
    assert(cmd(0xe0,"\0",1)); expect_sync(0);
    assert(!cmd(8,NULL,0) && !ap_on);
    ap_on=true; // idle legacy AP stays on only with safe power
    power_voltage(3450);
    a4_poll(&a);
    assert(!ap_on);
    a.used=a.sent=0;
    power_init();
    assert(cmd(0xe0,"\x02",1));
    expect_sync(1); tick_sync(); expect_sync(5);
    power_voltage(3800);
    for (int i=0;i<2;i++) { assert(cmd(0x12,names[i],27)); ack(0x12); }
    connected=false;
    memset(&a,0,sizeof a);
    fprintf(stderr,"PASS sync: dock, voice/record priority, unplug, timeout, retry cap, fragmented writes/ACK, CRC, 2 files, cancel, power admission\n");
}

void serve_sync(void)
{
    memset(&a,0,sizeof a);
    pipe_client=connected=true;
    begin_sync(2); expect_sync(2);
    until_phase(SYNC_OFF);
    expect_sync(4);
    assert(get32(a.bytes+6)>0);
    pipe_client=false;
}

void check_a4(void)
{
    memset(&a,0,sizeof a);
    check_names_and_framing();
    check_damaged_audio();
    check_pause_sync_failure();
    check_sync();
    assert(!cmd(8,NULL,0) && !cmd(0x1f,NULL,0));
    assert(!cmd(0x12,"0:/../file.wav",14) && !cmd(0x1b,"x",1));
    assert(!cmd(0x42,"x",1) && !cmd(0x54,NULL,0));
    control(1); assert(a.bytes[3]==2 && a.bytes[5]<=100 && !a.bytes[6] && a.bytes[11]==0x2f);
    power_init();
    assert(!cmd(1,NULL,0));
    power_voltage(4200);
    for (unsigned i=0;i<260;i++) power_inputs(i,true,1);
    control(1); assert(a.bytes[5]==100 && a.bytes[6]==1 && a.bytes[11]==0x2f);
    for (unsigned i=260;i<290;i++) power_inputs(i,true,3);
    for (unsigned i=0;i<15;i++) power_voltage(4200);
    control(1); assert(!a.bytes[6] && bean_power.full_hint && a.bytes[11]==0x2f);
    for (unsigned i=290;i<300;i++) power_inputs(i,true,0);
    control(1); assert(!a.bytes[6] && bean_power.charger_fault);
    // Both admission paths must reject the same unsafe dock, even if VBUS
    // remains high. The low-battery response is distinct from a charger fault.
    uint8_t legacy=0x0b,sync=0xe0,gate[VALUE_MAX];
    assert(bridge_a4(&legacy,1,gate)==2 && !gate[0] && gate[1]==2);
    assert(bridge_a4(&sync,1,gate)==7 && !gate[0] && gate[1]==1 && gate[2]==1);
    assert(!cmd(0x21,NULL,0) && !cmd(0x1b,NULL,0) && !ap_on && !recording);
    for (unsigned i=0;i<3;i++) power_voltage(3250);
    assert(bean_power.docked && bean_power.critical && power_release_requested());
    assert(bridge_a4(&legacy,1,gate)==2 && !gate[0] && gate[1]==1);
    assert(bridge_a4(&sync,1,gate)==7 && !gate[0] && gate[1]==1 && gate[2]==1);
    assert(cmd(0x21,NULL,0) && !ap_on); ack(0x0b);
    assert(!cmd(0x1b,NULL,0) && !recording);
    power_init(); power_voltage(3800);
    control(0x17);
    assert(a.bytes[3]==13 && !memcmp(a.bytes+5,"Bean-A4-0.5.3",13));
    assert(cmd(0xf6,"bean",4)); ack(0xf6);
    assert(cmd(0x13,"\x65\x53\xf1\x00",4)); ack(0x13);
    control(0x2e);
    assert(a.bytes[3]==8 && a.bytes[17]==0x2f);
    uint8_t capacity_reply[18],battery_reply[12];
    memcpy(capacity_reply,a.bytes,sizeof capacity_reply);
    assert(cmd(1,NULL,0) && a.used==12 && a.bytes[5]<100);
    memcpy(battery_reply,a.bytes,sizeof battery_reply);
    assert(cmd(0x2e,NULL,0) && a.capacity_pending);
    assert(!cmd(0x2e,NULL,0) && !cmd(0x1b,NULL,0));
    assert(!memcmp(battery_reply,a.bytes,sizeof battery_reply));
    ack(1);
    assert(!a.capacity_pending && a.used==18 && !memcmp(a.bytes,capacity_reply,18));
    ack(0x2e);
    assert(!a.used && !a.sent);
    assert(cmd(1,NULL,0) && cmd(0x2e,NULL,0));
    control(0x48);
    assert(!a.capacity_pending && !a.used);
    control(0x1a); assert(a.bytes[5]==0);
    control(0x1b);
    assert(cmd(1,NULL,0) && !cmd(0x2e,NULL,0) && !a.capacity_pending);
    ack(1);
    assert(!a.used);
    for (int i=0;i<26;i++) recorder_frame(audio,55,false,false);
    control(0x1c);
    for (int i=0;i<50;i++) recorder_frame(audio,85,true,false);
    assert(recording_paused && recorded_samples==26*320);
    control(0x1a); assert(a.bytes[5]==2);
    control(0x1f);
    for (int i=0;i<24;i++) recorder_frame(audio,65,false,false);
    assert(recorded_samples==16000 && !recording_paused);
    control(0x1d);
    assert(!recording);
    assert(a4_write(&a,(uint8_t[]){255,85,170,0,5,0},6));
    a4_step(&a); ack(5);
    char path[32]={0};
    memcpy(path,a.bytes+5,27);
    assert(!strncmp(path,"0:/1700000000-tf-",17));
    assert(!memcmp(a.bytes+32," -8252 B -1 s",13));
    a4_step(&a); ack(0x2f);
    check_preemption(path);
    A4Input input={0};
    uint8_t frame[32]={255,85,170,27,7};
    memcpy(frame+5,path,27);
    assert(a4_input(&a,&input,frame,20,0)==0);
    assert(a4_input(&a,&input,frame+20,12,1600000)==-1);
    for (int split=1;split<32;split++) {
        assert(a4_input(&a,&input,frame,split,2000000)==0);
        assert(a4_input(&a,&input,frame+split,32-split,2100000)==1);
        ack(0x2d);
    }
    assert(cmd(7,path,27)); ack(0x2d);
    assert(!memcmp(a.bytes+5,"\x00\x00\x20\x3c",4));
    assert(a4_write(&a,(uint8_t[]){255,85,170,2,0,8},6));
    a4_step(&a);
    assert(a.used==480 && !memcmp(a.bytes,"RIFF",4));
    control(0x48);
    assert(!a.sending && !cmd(8,NULL,0));
    assert(cmd(7,path,27)); ack(0x2d);
    assert(cmd(8,NULL,0));
    uint8_t wav[8252],direct[VALUE_MAX],req[REQUEST_MAX]={2};
    memcpy(req+7,path+3,24);
    size_t off=0;
    while (off<sizeof wav) {
        a4_step(&a);
        put32(req+3,(uint32_t)off);
        assert(a.used && bridge_file(req,31,direct)==a.used+15);
        assert(!memcmp(a.bytes,direct+15,a.used));
        memcpy(wav+off,a.bytes,a.used);
        off+=a.used; a.used=0;
    }
    a4_step(&a); ack(9);
    assert(get32(wav+48)==16000);
    check_agntora(path,wav,sizeof wav);
    assert(cmd(0x43,path,27)); a4_step(&a);
    assert(a.wifi && a.used==480); control(0x47);
    put32((uint8_t *)path+27,8123);
    assert(cmd(0x46,path,31)); a4_step(&a);
    assert(a.used==129 && !memcmp(a.bytes,wav+8123,129));
    a.used=0; a4_step(&a);
    assert(a.used==16 && !memcmp(a.bytes,"sendfile finish!",16));
    a.used=0; a4_step(&a);
    control(0x1b);
    recorder_frame(audio,55,false,false);
    assert(!cmd(0x12,path,27));
    assert(cmd(7,path,27)); ack(7); assert(a.bytes[5]==2);
    control(0x1c); control(0x1e);
    assert(!recording && !recording_paused);
    assert(cmd(0x12,path,27)); ack(0x12);
    assert(!cmd(0x12,path,27));
    assert(cmd(7,path,27)); ack(7); assert(a.bytes[5]==1);
    assert(cmd(5,NULL,0)); a4_step(&a); ack(0x2f);
    for (int i=0;i<3;i++) recorder_key(false);
    a4_poll(&a);
    for (int i=0;i<100;i++) {
        if (i==50) a4_poll(&a);
        recorder_key(true);
    }
    for (int i=0;i<3;i++) assert(!recorder_key(false));
    a4_poll(&a); ack(0x30);
    assert(!recording && cmd(0x30,"\x01",1)); ack(0x1b);
    assert(recording && !cmd(0x30,"\x01",1));
    recorder_frame(audio,55,false,false);
    for (int i=0;i<3;i++) recorder_key(false);
    for (int i=0;i<100;i++) {
        if (i==50) a4_poll(&a);
        recorder_key(true);
    }
    for (int i=0;i<3;i++) assert(!recorder_key(false));
    recorder_frame(audio,55,false,false);
    assert(!recording); a4_poll(&a);
    assert(a.used>42 && a.bytes[9]==5 && a.bytes[a.used-1]==0x2f);
    memcpy(path,a.bytes+10,27); ack(0x1d);
    assert(cmd(0x12,path,27)); ack(0x12);
    for (int i=0;i<100;i++) recorder_key(false);
    for (int i=0;i<3;i++) recorder_key(true);
    for (int i=0;i<3;i++) assert(!recorder_key(false));
    assert(record_toggle);
    recorder_frame(audio,55,false,false);
    assert(recording); control(0x1e);
    control(0x1b);
    for (int i=0;i<260;i++) assert(!recorder_key(true));
    assert(recording && !record_toggle);
    assert(!recorder_key(false) && !recorder_key(false));
    assert(recorder_key(false) && !recording && !record_toggle);
    for (int i=0;i<3;i++) recorder_key(false);
    check_key_queue();
    fprintf(stderr,"PASS A4: UTF-8, 05 split 5+1, 01/0B, BLE/TCP/list preemption (voice, low, App), key FIFO, 45 gestures\n");
    fprintf(stderr,"PASS A4: 1s WAV, pause/resume, state, save, list, full BLE readback, cancel, TCP mock/resume, discard, delete, malformed paths\n");
}
