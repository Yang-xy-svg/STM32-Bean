// Execute the real bridge + CRC framing against the STM32 recorder, replacing
// only the IDF hardware calls. The host test owns no physical SPI or flash.
#ifndef BEAN_TEST_DISK
#error Host fixture only
#endif
#include "recorder.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define BEAN_TEST_SPI 1
#define DMA_ATTR
#define ESP_OK 0
#define ESP_ERROR_CHECK(expr) assert((expr)==0)
#define ESP_LOGE(tag,...) do { if (0) fprintf(stderr,__VA_ARGS__); } while (0)
#define ESP_LOGI(tag,...) ESP_LOGE(tag,__VA_ARGS__)
#define pdMS_TO_TICKS(x) (x)
enum { GPIO_MODE_OUTPUT, ESP_PM_NO_LIGHT_SLEEP, SPI2_HOST, SPI_DMA_CH_AUTO };
typedef int esp_pm_lock_handle_t;
typedef struct {
    unsigned length, trans_len;
    uint8_t *tx_buffer,*rx_buffer;
} spi_slave_transaction_t;
typedef struct {
    int mosi_io_num,miso_io_num,sclk_io_num,quadwp_io_num,quadhd_io_num,max_transfer_sz;
} spi_bus_config_t;
typedef struct {
    int mode,spics_io_num,queue_size;
    void (*post_setup_cb)(spi_slave_transaction_t *);
    void (*post_trans_cb)(spi_slave_transaction_t *);
} spi_slave_interface_config_t;
static spi_slave_interface_config_t driver;
static spi_slave_transaction_t *queued;
static uint8_t reply[BEAN_SLOT];
static unsigned commands;
static int ready,cs=1,locked,enabled;
enum Failure { NORMAL, NO_REQUEST, NO_REPLY, BUSY_CS, LATE, BAD_CRC, TRUNCATED, NO_QUEUE };
static enum Failure failure;

static int gpio_set_level(int pin,int value) { assert(pin==10); ready=value; return 0; }
static int gpio_get_level(int pin) { assert(pin==4); return cs; }
static int gpio_set_direction(int pin,int mode) { assert(pin==10 && mode==GPIO_MODE_OUTPUT); return 0; }
static int esp_pm_lock_create(int type,int arg,const char *name,int *handle)
{ assert(type==ESP_PM_NO_LIGHT_SLEEP && !arg && name); *handle=1; return 0; }
static int esp_pm_lock_acquire(int h) { assert(h && !locked); locked=1; return 0; }
static int esp_pm_lock_release(int h) { assert(h && locked); locked=0; return 0; }
static int spi_slave_initialize(int host,const spi_bus_config_t *b,
                                const spi_slave_interface_config_t *s,int dma)
{
    assert(host==SPI2_HOST && dma==SPI_DMA_CH_AUTO && b->max_transfer_sz==512);
    assert(s->mode==1 && s->queue_size==1);
    driver=*s;
    enabled=1;
    return 0;
}
static int spi_slave_enable(int host)
{ assert(host==SPI2_HOST && !enabled && !queued); enabled=1; return 0; }
static int spi_slave_disable(int host)
{ assert(host==SPI2_HOST && enabled && !queued); enabled=0; return 0; }
static int spi_slave_queue_trans(int host,spi_slave_transaction_t *slot,unsigned delay)
{
    assert(host==SPI2_HOST && enabled && !queued && locked && !ready && !delay);
    if (failure==NO_QUEUE) { failure=NORMAL; return -1; }
    queued=slot;
    driver.post_setup_cb(slot);
    assert(ready);
    return 0;
}
static int spi_slave_queue_reset(int host)
{
    assert(host==SPI2_HOST && !ready && cs && queued);
    queued=NULL;
    failure=NORMAL;
    return 0;
}
static int spi_slave_get_trans_result(int host,spi_slave_transaction_t **done,unsigned delay)
{
    assert(host==SPI2_HOST);
    if (!queued) return -1;
    bool request=queued->tx_buffer[0]!=0;
    if (failure==BUSY_CS) { if (delay==400) cs=0; return -1; }
    if ((failure==NO_REQUEST && request) || (failure==NO_REPLY && !request)) return -1;
    if (failure==LATE && delay==400) return -1;
    assert(ready || failure==LATE);
    if (request) {
        uint8_t *p=queued->tx_buffer;
        assert(valid_slot(p,false));
        commands++;
        memset(reply,0,sizeof reply);
        size_t n=recorder_request(p[2],p+HEADER_SIZE,data_size(p),reply+HEADER_SIZE);
        if (n) seal(reply,p[2]|BEAN_REPLY,p[3],n);
        memset(queued->rx_buffer,0,BEAN_SLOT);
    } else {
        memcpy(queued->rx_buffer,reply,BEAN_SLOT);
        if (failure==BAD_CRC) queued->rx_buffer[HEADER_SIZE]^=1;
    }
    queued->trans_len=queued->length-(failure==TRUNCATED ? 8:0);
    if (!request || failure==LATE || failure==TRUNCATED) failure=NORMAL;
    driver.post_trans_cb(queued);
    *done=queued;
    queued=NULL;
    return 0;
}

#include "../main/bridge.c"

void check_transport(void)
{
    // Acknowledging a threshold update requires writable recorder storage.
    extern void test_disk_format(int exfat);
    test_disk_format(0);
    assert(recorder_mount());
    bridge_init();
    const uint8_t cmd[]="VAD_DB:80";
    uint8_t json[VALUE_MAX];
    const enum Failure tests[]={NO_REQUEST,NO_REPLY,LATE,BAD_CRC,TRUNCATED,NO_QUEUE};
    for (unsigned i=0;i<sizeof tests/sizeof tests[0];i++) {
        unsigned before=commands;
        failure=tests[i];
        assert(!bridge_command(cmd,sizeof cmd-1));
        assert(!locked && !ready && !queued && !pending && !enabled);
        unsigned executed=commands-before;
        assert(executed==(tests[i]==NO_REQUEST || tests[i]==NO_QUEUE ? 0u:1u));
        assert(bridge_status(json)>50 && json[0]=='{');
        assert(commands==before+executed+1); // no replay
    }
    failure=BUSY_CS;
    assert(!bridge_command(cmd,sizeof cmd-1));
    assert(queued && pending && !ready && locked);
    unsigned old_resets=resets;
    assert(!bridge_command(cmd,sizeof cmd-1));
    assert(resets==old_resets && !ready && pending);
    cs=1;
    assert(bridge_command((const uint8_t *)"VAD_DB:75",9));
    assert(threshold_db==75 && !locked && !pending && !queued && !enabled);
    assert(resets==old_resets+1 && timeouts==4);
    assert(!bridge_pair_display(true,1000000));
    assert(bridge_pair_display(true,12309)); // leading zero: 0 1 2 3 0 9
    uint32_t t=UINT32_MAX-50;
    assert(!recorder_pair_light(t,true));
    assert(recorder_pair_light(t+25,false) && recorder_pair_light(t+59,false));
    assert(!recorder_pair_light(t+60,true));
    assert(recorder_pair_light(t+92,false) && !recorder_pair_light(t+99,true));
    assert(recorder_pair_light(t+138,false) && recorder_pair_light(t+152,false));
    assert(!recorder_pair_light(t+159,true));
    assert(recorder_pair_light(t+1400,true) && !recorder_pair_light(t+1401,false));
    assert(bridge_pair_display(true,987654));
    assert(!recorder_pair_light(0,true) && recorder_pair_light(25,false));
    size_t len=bridge_status(json);
    assert(len && len<sizeof json);
    json[len]=0;
    assert(!strstr((char *)json,"987654") && !strstr((char *)json,"passkey"));
    assert(bridge_pair_display(false,0) && !recorder_pair_light(26,false));
    assert(!locked && !pending && !queued && !enabled);
    fprintf(stderr,"PASS private pairing display: leading zero, wrap, timeout, cancel and status redaction\n");
    fprintf(stderr,"PASS SPI bridge: request/reply timeout, late result, CRC, short slot, queue full, held CS, recovery without replay\n");
}
