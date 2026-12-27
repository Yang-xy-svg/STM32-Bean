#include "bridge.h"
#include "a4.h"
#include "nvs.h"
#include "power_policy.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_pm.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "soc/rtc.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

void ble_store_config_init(void);
static const char *TAG = "BeanC3";
static char name[A4_NAME_BYTES+1];
static uint8_t addr_type;
static uint16_t status_handle, peer = BLE_HS_CONN_HANDLE_NONE;
static bool subscribed;
static bool fast_adv = true;
static LinkPolicy link_policy;
static struct ble_npl_callout timer;
static uint8_t file_reply[VALUE_MAX], read_snapshot[VALUE_MAX];
static size_t file_len, snapshot_len;
static A4 a4;
static bool a4_mode, legacy_status;
static A4Input input;
static unsigned stalled;
static int64_t last_control;

bool a4_set_name(const uint8_t *p, size_t n)
{
    if (!a4_valid_name(p,n)) return false;
    char next[A4_NAME_BYTES+1]={0};
    memcpy(next,p,n);
    nvs_handle_t h;
    if (nvs_open("bean",NVS_READWRITE,&h)!=ESP_OK) return false;
    bool ok=nvs_set_str(h,"name",next)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    if (!ok || ble_svc_gap_device_name_set(next)) return false;
    strcpy(name,next); // reflected in advertising on disconnect
    return true;
}

static int receive_a4(const uint8_t *buf,size_t n)
{
    if (!subscribed) return BLE_ATT_ERR_UNLIKELY;
    int result=a4_input(&a4,&input,buf,n,esp_timer_get_time());
    if (result<0) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    if (!result) return 0;
    a4_mode=true;
    last_control=esp_timer_get_time();
    stalled=0;
    ble_npl_callout_reset(&timer,pdMS_TO_TICKS(1));
    return 0;
}

static int append(struct os_mbuf *om, const uint8_t *p, size_t n)
{
    if (!n) return BLE_ATT_ERR_UNLIKELY;
    return os_mbuf_append(om, p, n) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
}

static int access_value(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    uint16_t id = ble_uuid_u16(ctx->chr->uuid);
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        // NimBLE applies Read Blob offsets after this callback. Keep one stable snapshot.
        if (id == 0xfff1) {
            legacy_status=true;
            if (!ctx->offset) snapshot_len = bridge_status(read_snapshot);
            return append(ctx->om, read_snapshot, snapshot_len);
        }
        if (id == 0xfff2) return 0; // No Wi-Fi address.
        if (id == 0xfff5) return append(ctx->om, file_reply, file_len);
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    uint8_t buf[REQUEST_MAX];
    uint16_t len;
    if (id == 0xfff5) file_len = 0;
    if (ble_hs_mbuf_to_flat(ctx->om, buf, sizeof buf, &len) || !len)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (input.len && esp_timer_get_time()-input.time_us>1500000) input.len=0;
    if (id==0xfff3 && (a4_mode || input.len || buf[0]==0xff))
        return receive_a4(buf,len);
    if (a4_mode) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    if (id == 0xfff5) {
        file_len = bridge_file(buf, len, file_reply);
        if (file_len && buf[0] == 2 && file_reply[0] == 0)
            policy_chunk(&link_policy, esp_timer_get_time());
        return file_len ? 0 : BLE_ATT_ERR_UNLIKELY;
    }
    if (id == 0xfff4 && len == 10) {
        memmove(buf+5, buf, len);
        memcpy(buf, "TIME:", 5);
        len += 5;
    } else if (id != 0xfff3) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    if (!valid_command(buf, len)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    if (!bridge_command(buf, len)) return BLE_ATT_ERR_UNLIKELY;
    if (subscribed) ble_npl_callout_reset(&timer, pdMS_TO_TICKS(40));
    return 0;
}

#define READ_SEC (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN)
#define WRITE_SEC (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN)
static const struct ble_gatt_chr_def chars[] = {
    { .uuid = BLE_UUID16_DECLARE(0xfff1), .access_cb = access_value,
      .flags = READ_SEC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &status_handle },
    { .uuid = BLE_UUID16_DECLARE(0xfff2), .access_cb = access_value, .flags = READ_SEC },
    { .uuid = BLE_UUID16_DECLARE(0xfff3), .access_cb = access_value, .flags = WRITE_SEC | BLE_GATT_CHR_F_WRITE_NO_RSP },
    { .uuid = BLE_UUID16_DECLARE(0xfff4), .access_cb = access_value, .flags = WRITE_SEC },
    { .uuid = BLE_UUID16_DECLARE(0xfff5), .access_cb = access_value, .flags = READ_SEC | WRITE_SEC },
    {0}
};
static const struct ble_gatt_svc_def services[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0xfff0),
      .characteristics = chars },
    {0}
};

static int gap_event(struct ble_gap_event *e, void *arg);

static void advertise(void)
{
    size_t name_len=a4_advertised_len((const uint8_t *)name,strlen(name));
    ble_uuid16_t uuid = BLE_UUID16_INIT(0xfff0);
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .name = (uint8_t *)name, .name_len = name_len, .name_is_complete = name_len==strlen(name),
        .uuids16 = &uuid, .num_uuids16 = 1, .uuids16_is_complete = 1
    };
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
        // BLE advertising units are 0.625 ms.
        .itvl_min = fast_adv ? 160 : 1440, .itvl_max = fast_adv ? 240 : 1600
    };
    int rc = ble_gap_adv_set_fields(&fields);
    if (!rc) rc = ble_gap_adv_start(addr_type, NULL, fast_adv ? FAST_ADV_MS : BLE_HS_FOREVER,
                                    &params, gap_event, NULL);
    if (rc) {
        ESP_LOGW(TAG, "Advertising failed (%d), retrying", rc);
        ble_npl_callout_reset(&timer, pdMS_TO_TICKS(1000));
    } else ESP_LOGI(TAG, "Advertising %s (%s)", name, fast_adv ? "fast" : "slow");
}

static void tune_link(const struct ble_gap_conn_desc *desc)
{
    LinkMode mode = policy_request(&link_policy, esp_timer_get_time(),
                                   desc->conn_itvl, desc->conn_latency);
    if (mode == LINK_WAIT) return;
    // 75-105 ms with at most one skipped event when idle. During downloads
    // fall back to 15-30 ms only if the phone hasn't already selected it.
    struct ble_gap_upd_params params = {
        .itvl_min = mode == LINK_IDLE ? 60 : 12,
        .itvl_max = mode == LINK_IDLE ? 84 : 24,
        .latency = mode == LINK_IDLE ? 1 : 0,
        .supervision_timeout = 500
    };
    int rc = ble_gap_update_params(peer, &params);
    if (rc) ESP_LOGW(TAG, "Connection parameters unchanged (%d)", rc);
}

static void reset_a4(void)
{
    a4_ap(false);
    memset(&a4,0,sizeof a4);
    memset(&input,0,sizeof input);
    stalled=0;
    a4_mode=false;
    legacy_status=false;
}

static void tick_a4(void)
{
    int64_t now=esp_timer_get_time();
    a4_wifi_idle(now,a4.wifi || a4.sync.phase>SYNC_ARMED);
    unsigned sync_delay=a4_sync_tick(&a4,now);
    if (a4.sending) policy_chunk(&link_policy,esp_timer_get_time());
    if (a4.sending || a4.listing) a4_step(&a4);
    else if (a4.sync.phase<=SYNC_ARMED) a4_poll(&a4);
    if (a4.disconnect) {
        if (ble_gap_terminate(peer,BLE_ERR_REM_USER_CONN_TERM))
            ble_npl_callout_reset(&timer,pdMS_TO_TICKS(100));
        return;
    }
    if (a4.used) {
        last_control=now;
        size_t n=a4.used-a4.sent;
        if (a4.wifi) {
            int done=a4_send_tcp(a4.bytes+a4.sent,n);
            if (done<0) { a4_stop_tcp(); memset(&a4,0,sizeof a4); }
            else a4.sent+=(size_t)done;
        } else {
            size_t max=ble_att_mtu(peer)-3;
            if (n>max) n=max;
            struct os_mbuf *om=ble_hs_mbuf_from_flat(a4.bytes+a4.sent,n);
            if (om && !ble_gatts_notify_custom(peer,status_handle,om)) {
                a4.sent+=n;
                stalled=0;
            } else if (++stalled>500) {
                ble_gap_terminate(peer,BLE_ERR_REM_USER_CONN_TERM);
                return;
            }
        }
        if (a4.sent==a4.used) a4.sent=a4.used=0;
    }
    unsigned ms=(a4.used || a4.listing || a4.sending) ? (stalled ? 10:1):
                a4_poll_ms(now,last_control,a4.state!=0);
    if (!a4.used && !a4.listing && !a4.sending && sync_delay && a4.sync.phase>SYNC_ARMED) ms=sync_delay;
    ble_npl_callout_reset(&timer,pdMS_TO_TICKS(ms));
}

static void tick(struct ble_npl_event *event)
{
    if (peer == BLE_HS_CONN_HANDLE_NONE) {
        if (ble_hs_synced() && !ble_gap_adv_active()) advertise();
        return;
    }
    if (!subscribed) return;
    struct ble_gap_conn_desc desc;
    unsigned delay_ms = STATUS_IDLE_MS;
    if (!ble_gap_conn_find(peer, &desc) && desc.sec_state.encrypted && desc.sec_state.authenticated) {
        tune_link(&desc);
        if (a4_mode) { tick_a4(); return; }
        if (!legacy_status) {
            ble_npl_callout_reset(&timer,pdMS_TO_TICKS(500));
            return;
        }
        uint8_t json[VALUE_MAX + 1];
        size_t n = bridge_status(json);
        json[n] = 0;
        // The paired STM32 serializes this compact field in recorder.c.
        if (strstr((char *)json, "\"record\":\"ON\"")) delay_ms = STATUS_RECORD_MS;
        // Android falls back to long reads if the negotiated MTU is too small.
        if (n + 3 <= ble_att_mtu(peer)) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(json, n);
            if (om) ble_gatts_notify_custom(peer, status_handle, om);
        }
    }
    else if (a4_mode) reset_a4();
    ble_npl_callout_reset(&timer, pdMS_TO_TICKS(delay_ms));
}

static bool displaying;
static void clear_display(void)
{
    if (displaying) {
        displaying=false;
        // U1 also expires the display independently on a broken SPI link.
        (void)bridge_pair_display(false,0);
    }
}

static void clear_session(void)
{
    clear_display();
    ble_npl_callout_stop(&timer);
    peer = BLE_HS_CONN_HANDLE_NONE;
    fast_adv = true;
    subscribed = false;
    reset_a4();
    file_len = snapshot_len = 0;
    memset(file_reply, 0, sizeof file_reply);
}

static int gap_event(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status) advertise();
        else {
            peer = e->connect.conn_handle;
            policy_begin(&link_policy, esp_timer_get_time());
            ble_gap_security_initiate(peer);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        clear_session();
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (peer == BLE_HS_CONN_HANDLE_NONE) {
            fast_adv = false;
            advertise();
        }
        break;
    case BLE_GAP_EVENT_CONN_UPDATE: {
        struct ble_gap_conn_desc d;
        if (!ble_gap_conn_find(e->conn_update.conn_handle, &d))
            ESP_LOGI(TAG, "BLE interval=%u x 1.25 ms, latency=%u, status=%d",
                     d.conn_itvl, d.conn_latency, e->conn_update.status);
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (e->subscribe.attr_handle == status_handle) {
            subscribed = e->subscribe.cur_notify;
            if (!subscribed) reset_a4();
            if (subscribed) ble_npl_callout_reset(&timer, pdMS_TO_TICKS(100));
        }
        break;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (e->passkey.params.action == BLE_SM_IOACT_DISP) {
            struct ble_sm_io io = { .action = BLE_SM_IOACT_DISP, .passkey = esp_random() % 1000000 };
            displaying=true;
            if (!bridge_pair_display(true,io.passkey)) {
                clear_display();
                ble_gap_terminate(e->passkey.conn_handle,BLE_ERR_REM_USER_CONN_TERM);
                return BLE_HS_EUNKNOWN;
            }
            int rc=ble_sm_inject_io(e->passkey.conn_handle, &io);
            if (rc) {
                clear_display();
                ble_gap_terminate(e->passkey.conn_handle,BLE_ERR_REM_USER_CONN_TERM);
            }
            return rc;
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        {
            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(e->repeat_pairing.conn_handle, &desc) ||
                ble_store_util_delete_peer(&desc.peer_id_addr))
                return BLE_GAP_REPEAT_PAIRING_IGNORE;
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
    case BLE_GAP_EVENT_ENC_CHANGE:
        clear_display();
        if (e->enc_change.status) ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);
        break;
    }
    return 0;
}

static void synced(void)
{
    ESP_ERROR_CHECK(ble_hs_util_ensure_addr(0));
    ESP_ERROR_CHECK(ble_hs_id_infer_auto(0, &addr_type));
    advertise();
}

static void reset(int why)
{
    ESP_LOGW(TAG, "BLE reset %d", why);
    clear_session();
}

static void host(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    const esp_pm_config_t pm = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = 40,
        .light_sleep_enable = true
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm));
    if (rtc_clk_slow_src_get()==SOC_RTC_SLOW_CLK_SRC_XTAL32K)
        ESP_LOGI(TAG,"Y2 32768 Hz selected");
    else
        ESP_LOGW(TAG,"Y2 unavailable, check RTC fallback and BLE sleep current");
    bridge_init();
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    snprintf(name, sizeof name, "录音豆-%02X%02X", mac[4], mac[5]);
    nvs_handle_t h;
    if (nvs_open("bean",NVS_READONLY,&h)==ESP_OK) {
        char saved[A4_NAME_BYTES+1];
        size_t len=sizeof saved;
        if (nvs_get_str(h,"name",saved,&len)==ESP_OK &&
            len>1 && a4_valid_name((const uint8_t *)saved,len-1)) strcpy(name,saved);
        nvs_close(h);
    }
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = synced;
    ble_hs_cfg.reset_cb = reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(name));
    ESP_ERROR_CHECK(ble_gatts_count_cfg(services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(services));
    ble_npl_callout_init(&timer, nimble_port_get_dflt_eventq(), tick, NULL);
    nimble_port_freertos_init(host);
}

