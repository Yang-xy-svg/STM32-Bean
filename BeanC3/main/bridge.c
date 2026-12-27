#include "bridge.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_slave.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_pm.h"

// U3 pin functions are fixed by Recorder R5.3, independent of UART0 logs.
enum { CS_N=4, MISO=5, SCK=6, MOSI=7, RDY=10 };
static DMA_ATTR uint8_t tx[BEAN_SLOT],rx[BEAN_SLOT];
static spi_slave_transaction_t transaction;
static esp_pm_lock_handle_t awake;
static bool pending;

static void armed(spi_slave_transaction_t *t) { gpio_set_level(RDY,1); }
static void complete(spi_slave_transaction_t *t) { gpio_set_level(RDY,0); }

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

// The STM32 clocks one slot per RDY assertion. Never reuse a queued DMA
// descriptor, even on timeout. An all-zero slot cannot trigger a command.
static bool slot(bool request)
{
    spi_slave_transaction_t *done=NULL;
    transaction=(spi_slave_transaction_t){.length=8*BEAN_SLOT,.tx_buffer=tx,.rx_buffer=rx};
    if (spi_slave_queue_trans(SPI2_HOST,&transaction,0)!=ESP_OK) return false;
    pending=true;
    if (spi_slave_get_trans_result(SPI2_HOST,&done,pdMS_TO_TICKS(400))!=ESP_OK) {
        // Withdraw an unclocked command so a later recovery cannot replay
        // a stale action. A zero-filled read slot may finish after a slow
        // storage operation and is drained by the next exchange.
        if (request) gpio_set_level(RDY,0);
        ESP_LOGE("bean","SPI %s timeout, check U1/PC5",request ? "request":"reply");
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
        spi_slave_transaction_t *done;
        if (spi_slave_get_trans_result(SPI2_HOST,&done,0)!=ESP_OK) return 0;
        pending=false;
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
    if (online) return len;
    memcpy(out, offline, sizeof offline - 1);
    return sizeof offline - 1;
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
    if (out[0] >= 2 && out[0] <= 5) return n == 3 ? n : 0;
    if (out[0] > 1 || n < 15 || get32(out+11) != bean_crc(out+15, n-15)) return 0;
    return n;
}
