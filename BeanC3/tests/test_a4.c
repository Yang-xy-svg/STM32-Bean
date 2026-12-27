#include "../main/a4.h"
#include "../main/bridge.h"
#include "recorder.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

size_t bridge_a4(const uint8_t *p,size_t n,uint8_t *o) { return recorder_request(BEAN_A4,p,n,o); }
size_t bridge_file(const uint8_t *p,size_t n,uint8_t *o) { return recorder_request(BEAN_FILE,p,n,o); }
bool a4_set_name(const uint8_t *p,size_t n) { return n==4 && !memcmp(p,"bean",4); }
bool a4_ap(bool enable) { return !enable; }
bool a4_tcp_ready(void) { return true; }
void a4_stop_tcp(void) {}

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
    a.used=a.sent=0;
}

static void control(unsigned op)
{
    assert(cmd(op,NULL,0));
    ack(op);
}

void check_a4(void)
{
    memset(&a,0,sizeof a);
    assert(!cmd(8,NULL,0) && !cmd(0x1f,NULL,0));
    assert(!cmd(0x12,"0:/../file.wav",14) && !cmd(0x1b,"x",1));
    assert(!cmd(1,NULL,0) && !cmd(0x42,"x",1));
    control(0x17);
    assert(a.bytes[15]=='1');
    assert(cmd(0xf6,"bean",4)); ack(0xf6);
    assert(cmd(0x13,"\x65\x53\xf1\x00",4)); ack(0x13);
    control(0x2e);
    assert(a.bytes[3]==8 && a.bytes[17]==0x2f);
    control(0x1a); assert(a.bytes[5]==0);
    control(0x1b);
    for (int i=0;i<26;i++) recorder_frame(audio,55,false);
    control(0x1c);
    for (int i=0;i<50;i++) recorder_frame(audio,85,true);
    assert(recording_paused && recorded_samples==26*320);
    control(0x1a); assert(a.bytes[5]==2);
    control(0x1f);
    for (int i=0;i<24;i++) recorder_frame(audio,65,false);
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
        put32(req+3,off);
        assert(a.used && bridge_file(req,31,direct)==a.used+15);
        assert(!memcmp(a.bytes,direct+15,a.used));
        memcpy(wav+off,a.bytes,a.used);
        off+=a.used; a.used=0;
    }
    a4_step(&a); ack(9);
    assert(get32(wav+48)==16000);
    assert(cmd(0x43,path,27)); a4_step(&a);
    assert(a.wifi && a.used==480); control(0x47);
    put32((uint8_t *)path+27,8123);
    assert(cmd(0x46,path,31)); a4_step(&a);
    assert(a.used==129 && !memcmp(a.bytes,wav+8123,129));
    a.used=0; a4_step(&a);
    assert(a.used==16 && !memcmp(a.bytes,"sendfile finish!",16));
    a.used=0; a4_step(&a);
    control(0x1b);
    recorder_frame(audio,55,false);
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
    recorder_frame(audio,55,false);
    for (int i=0;i<3;i++) recorder_key(false);
    for (int i=0;i<100;i++) {
        if (i==50) a4_poll(&a);
        recorder_key(true);
    }
    for (int i=0;i<3;i++) assert(!recorder_key(false));
    recorder_frame(audio,55,false);
    assert(!recording); a4_poll(&a);
    assert(a.used>42 && a.bytes[9]==5 && a.bytes[a.used-1]==0x2f);
    memcpy(path,a.bytes+10,27); ack(0x1d);
    assert(cmd(0x12,path,27)); ack(0x12);
    for (int i=0;i<100;i++) recorder_key(false);
    for (int i=0;i<3;i++) recorder_key(true);
    for (int i=0;i<3;i++) assert(!recorder_key(false));
    assert(record_toggle);
    recorder_frame(audio,55,false);
    assert(recording); control(0x1e);
    control(0x1b);
    for (int i=0;i<260;i++) assert(!recorder_key(true));
    assert(recording && !record_toggle);
    assert(!recorder_key(false) && !recorder_key(false));
    assert(recorder_key(false) && !recording && !record_toggle);
    for (int i=0;i<3;i++) recorder_key(false);
    fprintf(stderr,"PASS A4: 1s WAV, pause/resume, state, save, list, full BLE readback, cancel, TCP mock/resume, discard, delete, malformed paths\n");
}
