// Host-only integration test. Reuse test_spi.c and the TCP mocks in test_a4.c.
#if !defined(BEAN_TEST_DISK) || !defined(CONFIG_BEAN_BLE_TEST)
#error "Build with the R5.3 BLE test profile"
#endif
#include "../main/a4.h"
#include "power.h"
#include "recorder.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

extern void check_transport(void);
extern void test_disk_format(int exfat);
extern void test_disk_remove(void);

int main(void)
{
    power_init();
    power_voltage(3800);
    check_transport();
    test_disk_remove();
    assert(!recorder_mount()); // restore the missing-media fixture
    A4 a={.agntora=true};
    A4Input in={0};
    const uint8_t battery[]={0xff,0x55,0xaa,0,1};
    const uint8_t capacity[]={0xff,0x55,0xaa,0,0x2e};
    const uint8_t sync[]={0xff,0x55,0xaa,1,0xe0,1};
    const uint8_t wifi[]={0xff,0x55,0xaa,0,0x21};
    assert(!a4_write(&a,sync,sizeof sync) && !a4_write(&a,wifi,sizeof wifi));
    assert(!a4_ap_active() && a.sync.phase==SYNC_OFF);
    assert(a4_write(&a,battery,5) && !a4_write(&a,capacity,5));
    assert(a.used==12 && !a.capacity_pending);
    a4_reply_sent(&a);
    for (int fs=0;fs<2;fs++) {
        test_disk_format(fs);
        assert(recorder_mount());
        assert(a4_input(&a,&in,battery,5,1000)==1);
        assert(a4_input(&a,&in,capacity,3,2000)==0);
        assert(a4_input(&a,&in,capacity+3,2,3000)==1);
        assert(a.used==12 && a.bytes[4]==1 && a.bytes[5]<100 && a.bytes[11]==0x2f);
        a4_reply_sent(&a);
        assert(a.used==18 && a.bytes[4]==0x2e && a.bytes[17]==0x2f);
        assert(memcmp(a.bytes+5,"\0\0\0\0",4)>0 && memcmp(a.bytes+5,a.bytes+9,4)>=0);
        a4_reply_sent(&a);
        assert(!a.used && !a.capacity_pending);
    }
    const uint8_t get[]={0xff,0x55,0xaa,3,0xf7,'B','V',1};
    uint8_t set[]={0xff,0x55,0xaa,5,0xf7,'B','V',1,65,8};
    assert(a4_write(&a,get,sizeof get) && a.used==10 && a.bytes[8]==75 && a.bytes[9]==5);
    a4_reply_sent(&a);
    assert(a4_input(&a,&in,set,6,4000)==0);
    assert(a4_input(&a,&in,set+6,4,5000)==1 && a.used==10 && !memcmp(a.bytes,set,10));
    a4_reply_sent(&a);
    assert(recorder_shutdown() && recorder_mount());
    assert(a4_write(&a,get,sizeof get) && a.used==10 && !memcmp(a.bytes,set,10));
    a4_reply_sent(&a);
    set[8]=101;
    assert(!a4_write(&a,set,sizeof set));
    set[8]=30; set[9]=0;
    assert(!a4_write(&a,set,sizeof set));
    set[9]=31;
    assert(!a4_write(&a,set,sizeof set));
    set[9]=30; set[7]=2;
    assert(!a4_write(&a,set,sizeof set));
    set[7]=1;
    uint8_t control[]={0xff,0x55,0xaa,0,0x1b};
    for (int i=0;i<2;i++) {
        control[4]=0x1b+i;
        assert(a4_write(&a,control,sizeof control));
        a4_reply_sent(&a);
        assert(!a4_write(&a,set,sizeof set));
        assert(a4_write(&a,get,sizeof get) && a.bytes[8]==65 && a.bytes[9]==8);
        a4_reply_sent(&a);
    }
    control[4]=0x1e;
    assert(a4_write(&a,control,sizeof control));
    a4_reply_sent(&a);
    assert(a4_write(&a,set,sizeof set) && !memcmp(a.bytes,set,10));
    puts("PASS: BLE F7 + SPI voice settings, invalid input, busy and paused");
    puts("PASS: BLE test profile, SPI 01 + fragmented 2E, missing storage, Wi-Fi and E0 blocked");
    return 0;
}
