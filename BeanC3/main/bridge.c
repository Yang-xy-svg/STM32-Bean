#include "bridge.h"
#include "a4.h"
#include <string.h>
#ifndef BEAN_TEST_SPI
#include "driver/gpio.h"
#include "driver/spi_slave.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_private/spi_slave_internal.h" // ESP-IDF 5.5.4 queue reset
#include "freertos/task.h"
#endif

// U3 pin functions are fixed by Recorder R5.3, independent of UART0 logs.
enum { CS_N=4, MISO=5, SCK=6, MOSI=7, RDY=10 };
static DMA_ATTR uint8_t tx[BEAN_SLOT],rx[BEAN_SLOT];
static spi_slave_transaction_t transaction;
static esp_pm_lock_handle_t awake;
static bool pending;
static volatile bool allow_ready;
static unsigned timeouts, resets;

static void armed(spi_slave_transaction_t *t) { (void)t; if (allow_ready) gpio_set_level(RDY,1); }
static void complete(spi_slave_transaction_t *t) { (void)t; gpio_set_level(RDY,0); }

void bridge_init(void)
{
    ESP_ERROR_CHECK(gpio_set_level(RDY,0));
    ESP_ERROR_CHECK(gpio_set_direction(RDY,GPIO_MODE_OUTPUT));
    const spi_bus_config_t bus={
        .mosi_io_num=MOSI,.miso_io_num=MISO,.sclk_io_num=SCK,
        .quadwp_io_num=-1,.quadhd_io_num=-1,.max_transfer_sz=BEAN_SLOT
    };
    const spi_slave_interface_config_t slave={
        .mode=1,.spics_io_num=CS_N,.queue_size=1,
        .post_setup_cb=armed,.post_trans_cb=complete
    };
    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP,0,"bean_spi",&awake));
    ESP_ERROR_CHECK(spi_slave_initialize(SPI2_HOST,&bus,&slave,SPI_DMA_CH_AUTO));
    ESP_ERROR_CHECK(spi_slave_disable(SPI2_HOST));
}

// Withdraw RDY first. The master checks it and takes CS low with interrupts
// masked. Do not recycle DMA memory or reset the IDF queue under active CS.
// If CS stays stuck, leave the descriptor and lock alone, and try to retire
// them on the next call. Never reissue the timed-out command.
static bool retire(void)
{
    spi_slave_transaction_t *done=NULL;
    allow_ready=false;
    gpio_set_level(RDY,0);
    // Allow an in-flight transfer (including a late completion) to drain.
    if (spi_slave_get_trans_result(SPI2_HOST,&done,pdMS_TO_TICKS(6))!=ESP_OK) {
        if (!gpio_get_level(CS_N)) return false;
        if (spi_slave_queue_reset(SPI2_HOST)!=ESP_OK) return false;
        // A completion could have raced the end of the guard interval.
        (void)spi_slave_get_trans_result(SPI2_HOST,&done,0);
        ++resets;
    }
    pending=false;
    return true;
}

// The STM32 clocks one slot per RDY assertion. Never reuse a queued DMA
// descriptor, even on timeout. An all-zero slot cannot trigger a command.
static bool slot(bool request)
{
    spi_slave_transaction_t *done=NULL;
    transaction=(spi_slave_transaction_t){.length=8*BEAN_SLOT,.tx_buffer=tx,.rx_buffer=rx};
    allow_ready=true;
    if (spi_slave_queue_trans(SPI2_HOST,&transaction,0)!=ESP_OK) {
        allow_ready=false;
        return false;
    }
    pending=true;
    if (spi_slave_get_trans_result(SPI2_HOST,&done,pdMS_TO_TICKS(400))!=ESP_OK) {
        ++timeouts;
        bool idle=retire();
        ESP_LOGE("bean","SPI %s timeout #%u, queue resets=%u idle=%d",
                 request ? "request":"reply",timeouts,resets,(int)idle);
        return false;
    }
    pending=false;
    return done==&transaction && done->trans_len==8*BEAN_SLOT;
}

static size_t exchange(uint8_t op,const uint8_t *data,size_t len,uint8_t *out)
{
    static uint8_t seq;
    if (len>REQUEST_MAX) return 0;
    if (pending) {
        if (!retire()) return 0;
        ESP_ERROR_CHECK(spi_slave_disable(SPI2_HOST));
        ESP_ERROR_CHECK(esp_pm_lock_release(awake));
    }
    ESP_ERROR_CHECK(esp_pm_lock_acquire(awake));
    ESP_ERROR_CHECK(spi_slave_enable(SPI2_HOST));
    size_t n=0;
    memset(tx,0,sizeof tx);
    if (len) memcpy(tx+HEADER_SIZE,data,len);
    seal(tx,op,++seq,len);
    if (slot(true)) {
        memset(tx,0,sizeof tx);
        if (slot(false) && valid_slot(rx,true) && rx[2]==(op|BEAN_REPLY) && rx[3]==seq) {
            n=data_size(rx);
            memcpy(out,rx+HEADER_SIZE,n);
        }
    }
    if (!pending) {
        ESP_ERROR_CHECK(spi_slave_disable(SPI2_HOST));
        ESP_ERROR_CHECK(esp_pm_lock_release(awake));
    }
    return n;
}

size_t bridge_a4(const uint8_t *request, size_t len, uint8_t *out)
{
    return exchange(BEAN_A4,request,len,out);
}

bool bridge_pair_display(bool active,uint32_t code)
{
    uint8_t request[4],reply[VALUE_MAX];
    if (active && code>=1000000u) return false;
    put32(request,code);
    return exchange(BEAN_PAIR,request,active ? 4:0,reply)==1 && reply[0]==0;
}

size_t bridge_status(uint8_t *out)
{
    static int previous = -1;
    static const char offline[] =
        "{\"record\":\"OFF\",\"sdcard\":\"NONE\",\"wifi_state\":\"OFF\",\"mcu\":\"OFFLINE\"}";
    size_t len = exchange(BEAN_STATUS, NULL, 0, out);
    bool online = len >= 2 && out[0] == '{' && out[len-1] == '}';
    if (previous != online) {
        ESP_LOGI("bean", "STM32 %s", online ? "online" : "offline");
        previous = online;
    }
    if (!online) {
        len=sizeof offline-1;
        memcpy(out,offline,len);
    }
    // U3 owns Wi-Fi. The SPI value need not be NUL-terminated. Patch only
    // this exact field and keep the BLE read snapshot consistent for long reads.
    if (a4_ap_active()) {
        static const char field[]="\"wifi_state\":\"OFF\"";
        for (size_t i=0;i+sizeof field-1<=len;++i) {
            if (memcmp(out+i,field,sizeof field-1)) continue;
            size_t close=i+sizeof field-2;
            out[close-2]='N';
            memmove(out+close-1,out+close,len-close);
            --len;
            break;
        }
    }
    return len;
}

bool bridge_command(const uint8_t *command, size_t len)
{
    uint8_t reply[VALUE_MAX];
    return valid_command(command, len) &&
           exchange(BEAN_CONTROL, command, len, reply) == 1 && reply[0] == 0;
}

size_t bridge_file(const uint8_t *request, size_t len, uint8_t *out)
{
    if (!valid_request(request, len)) return 0;
    size_t n = exchange(BEAN_FILE, request, len, out);
    if (n < 3 || memcmp(request+1, out+1, 2)) return 0;
    if (out[0] >= 2 && out[0] <= 6) return n == 3 ? n : 0;
    if (out[0] > 1 || n < 15 || get32(out+11) != bean_crc(out+15, n-15)) return 0;
    return n;
}
