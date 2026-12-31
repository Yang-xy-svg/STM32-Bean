#include "bridge.h"
#include "a4.h"
#include "ble_profile.h"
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
#include "host/ble_hs_id.h"
#include "sdkconfig.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#ifdef CONFIG_BEAN_BLE_TEST
#if defined(CONFIG_BT_NIMBLE_SECURITY_ENABLE) || defined(CONFIG_BEAN_A4_WIFI) || defined(CONFIG_BEAN_LEGACY_FFF0)
#error "Use the isolated BLE test configuration with SMP, Wi-Fi and FFF0 off"
#endif
#define NUS_WRITE BLE_GATT_CHR_F_WRITE
#define PROFILE_KEY "r53test052"
#define PROFILE_NAME "OPEN TEST"
#else
#if !defined(CONFIG_BT_NIMBLE_SECURITY_ENABLE) || !defined(CONFIG_BT_NIMBLE_NVS_PERSIST) || !defined(CONFIG_BT_NIMBLE_SM_SC)
#error "Production requires authenticated pairing and stored bonds"
#endif
void ble_store_config_init(void);
#define NUS_WRITE (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN)
#ifdef CONFIG_BEAN_LEGACY_FFF0
#define PROFILE_KEY "r53dual052"
#define PROFILE_NAME "PAIRED + FFF0"
#else
#define PROFILE_KEY "r53nus052"
#define PROFILE_NAME "PAIRED"
#endif
#endif
static const char *TAG = "BeanC3";
static char name[A4_NAME_BYTES+1];
static uint8_t addr_type;
static uint16_t status_handle, nus_handle, peer = BLE_HS_CONN_HANDLE_NONE;
static BleRoute route;
static bool fast_adv = true;
static LinkPolicy link_policy;
static struct ble_npl_callout timer;
static uint8_t file_reply[VALUE_MAX], read_snapshot[VALUE_MAX];
static size_t file_len, snapshot_len;
static A4 a4;
static bool legacy_status;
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

static int receive_a4(const uint8_t *buf,size_t n,uint8_t channel)
{
    if (!route_accept(&route,channel)) return BLE_ATT_ERR_UNLIKELY;
    a4.agntora=channel==CHANNEL_NUS;
    if (!input.len && n>=5 && buf[0]==0xff && (buf[4]==1 || buf[4]==0x2e))
        ESP_LOGI(TAG,"%s query %02X",a4.agntora ? "NUS":"FFF",buf[4]);
    int result=a4_input(&a4,&input,buf,n,esp_timer_get_time());
    route.fragment=input.len ? channel:CHANNEL_NONE;
    if (result<0) {
        ESP_LOGW(TAG,"A4 request rejected; check framing, power, SPI and recorder state");
        return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (!result) return 0;
    route.active=channel;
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

static void expire_fragment(void)
{
    if (input.len && esp_timer_get_time()-input.time_us>1500000) {
        input.len=0;
        route.fragment=CHANNEL_NONE;
    }
}

static int access_value(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    // The only writable 128-bit characteristic is NUS RX. It never accepts
    // legacy ASCII commands or serves the legacy JSON/file snapshots.
    bool nus = ctx->chr->uuid->type == BLE_UUID_TYPE_128;
    uint16_t id = nus ? 0 : ble_uuid_u16(ctx->chr->uuid);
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
    expire_fragment();
    if (nus) return receive_a4(buf,len,CHANNEL_NUS);
    if (id==0xfff3 && (route.active || input.len || buf[0]==0xff))
        return receive_a4(buf,len,CHANNEL_FFF);
    if (route.active || route.fragment) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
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
    if (route.subscribed & CHANNEL_FFF) ble_npl_callout_reset(&timer, pdMS_TO_TICKS(40));
    return 0;
}

// R5.3 has a static database for each identity. Keep 1801 read-only so
// clients that discover by properties cannot pick it as a UART service.
#if MYNEWT_VAL(BLE_GATT_CACHING) || MYNEWT_VAL(BLE_EATT_CHAN_NUM) || \
    MYNEWT_VAL(BLE_ATT_SVR_NOTIFY_MULTI) || MYNEWT_VAL(BLE_DYNAMIC_SERVICE)
#error "This GATT profile requires a static server without caching, EATT or multiple notifications"
#endif
static int server_features(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    static const uint8_t features = 0;
    if (ctx->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_READ_NOT_PERMITTED;
    return append(ctx->om,&features,1);
}
static const struct ble_gatt_chr_def gatt_chars[] = {
    { .uuid=BLE_UUID16_DECLARE(BLE_SVC_GATT_CHR_SERVER_SUPPORTED_FEAT_UUID16),
      .access_cb=server_features, .flags=BLE_GATT_CHR_F_READ },
    {0}
};

#ifdef CONFIG_BEAN_LEGACY_FFF0
#define READ_SEC (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN)
#define WRITE_SEC NUS_WRITE
static const struct ble_gatt_chr_def chars[] = {
    { .uuid = BLE_UUID16_DECLARE(0xfff1), .access_cb = access_value,
      .flags = READ_SEC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &status_handle },
    { .uuid = BLE_UUID16_DECLARE(0xfff2), .access_cb = access_value, .flags = READ_SEC },
    { .uuid = BLE_UUID16_DECLARE(0xfff3), .access_cb = access_value, .flags = WRITE_SEC | BLE_GATT_CHR_F_WRITE_NO_RSP },
    { .uuid = BLE_UUID16_DECLARE(0xfff4), .access_cb = access_value, .flags = WRITE_SEC },
    { .uuid = BLE_UUID16_DECLARE(0xfff5), .access_cb = access_value, .flags = READ_SEC | WRITE_SEC },
    {0}
};
#endif
static const ble_uuid128_t nus_service=BLE_UUID128_INIT(BEAN_NUS_UUID(1));
static const ble_uuid128_t nus_rx=BLE_UUID128_INIT(BEAN_NUS_UUID(2));
static const ble_uuid128_t nus_tx=BLE_UUID128_INIT(BEAN_NUS_UUID(3));
static const struct ble_gatt_chr_def nus_chars[] = {
    { .uuid=&nus_rx.u, .access_cb=access_value,
      .flags=NUS_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP },
    { .uuid=&nus_tx.u, .access_cb=access_value,
      .flags=BLE_GATT_CHR_F_NOTIFY, .val_handle=&nus_handle },
    {0}
};
static const struct ble_gatt_svc_def services[] = {
    { .type=BLE_GATT_SVC_TYPE_PRIMARY, .uuid=&nus_service.u,
      .characteristics=nus_chars },
    { .type=BLE_GATT_SVC_TYPE_PRIMARY, .uuid=BLE_UUID16_DECLARE(0x1801),
      .characteristics=gatt_chars },
#ifdef CONFIG_BEAN_LEGACY_FFF0
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0xfff0),
      .characteristics = chars },
#endif
    {0}
};

static int gap_event(struct ble_gap_event *e, void *arg);

static void advertise(void)
{
    size_t name_len=a4_advertised_len((const uint8_t *)name,strlen(name));
#ifdef CONFIG_BEAN_LEGACY_FFF0
    ble_uuid16_t uuid = BLE_UUID16_INIT(0xfff0);
#endif
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
#ifdef CONFIG_BEAN_LEGACY_FFF0
        .uuids16 = &uuid, .num_uuids16 = 1, .uuids16_is_complete = 1,
#endif
        .uuids128 = &nus_service, .num_uuids128 = 1, .uuids128_is_complete = 1
    };
    // Keep the full UTF-8 name in the scan response.
    struct ble_hs_adv_fields response = {
        .name = (uint8_t *)name, .name_len = name_len, .name_is_complete = name_len==strlen(name)
    };
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
        // BLE advertising units are 0.625 ms.
        .itvl_min = fast_adv ? 160 : 1440, .itvl_max = fast_adv ? 240 : 1600
    };
    int rc = ble_gap_adv_set_fields(&fields);
    if (!rc) rc = ble_gap_adv_rsp_set_fields(&response);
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
    route.active=route.fragment=CHANNEL_NONE;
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
            uint16_t handle=route.active==CHANNEL_NUS ? nus_handle:status_handle;
            if (om && !ble_gatts_notify_custom(peer,handle,om)) {
                a4.sent+=n;
                stalled=0;
            } else if (++stalled>500) {
                ble_gap_terminate(peer,BLE_ERR_REM_USER_CONN_TERM);
                return;
            }
        }
        if (a4.sent==a4.used) a4_reply_sent(&a4);
    }
    unsigned ms=(a4.used || a4.listing || a4.sending) ? (stalled ? 10:1):
                a4_poll_ms(now,last_control,a4.state!=0);
    if (!a4.used && !a4.listing && !a4.sending && sync_delay && a4.sync.phase>SYNC_ARMED) ms=sync_delay;
    ble_npl_callout_reset(&timer,pdMS_TO_TICKS(ms));
}

static bool link_ready(struct ble_gap_conn_desc *desc)
{
    if (ble_gap_conn_find(peer,desc)) return false;
#ifdef CONFIG_BEAN_BLE_TEST
    return true;
#else
    return desc->sec_state.encrypted && desc->sec_state.authenticated;
#endif
}

static void tick(struct ble_npl_event *event)
{
    if (peer == BLE_HS_CONN_HANDLE_NONE) {
        if (ble_hs_synced() && !ble_gap_adv_active()) advertise();
        return;
    }
    if (!route.subscribed) return;
    expire_fragment();
    struct ble_gap_conn_desc desc;
    unsigned delay_ms = STATUS_IDLE_MS;
    if (link_ready(&desc)) {
        tune_link(&desc);
        if (route.active) { tick_a4(); return; }
        if (!legacy_status || !(route.subscribed & CHANNEL_FFF) || route.fragment) {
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
    else if (route.active || route.fragment) reset_a4();
    ble_npl_callout_reset(&timer, pdMS_TO_TICKS(delay_ms));
}

#ifndef CONFIG_BEAN_BLE_TEST
static bool displaying;
static void clear_display(void)
{
    if (displaying) {
        displaying=false;
        // U1 also expires the display independently on a broken SPI link.
        (void)bridge_pair_display(false,0);
    }
}

#endif

static void clear_session(void)
{
#ifndef CONFIG_BEAN_BLE_TEST
    clear_display();
#endif
    ble_npl_callout_stop(&timer);
    peer = BLE_HS_CONN_HANDLE_NONE;
    fast_adv = true;
    route = (BleRoute){0};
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
            ESP_LOGI(TAG,"BLE connected (%s)",PROFILE_NAME);
#ifndef CONFIG_BEAN_BLE_TEST
            if (ble_gap_security_initiate(peer))
                ble_gap_terminate(peer,BLE_ERR_REM_USER_CONN_TERM);
#endif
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
        if ((status_handle && e->subscribe.attr_handle == status_handle) ||
            e->subscribe.attr_handle == nus_handle) {
            uint8_t channel=e->subscribe.attr_handle==nus_handle ? CHANNEL_NUS:CHANNEL_FFF;
            ESP_LOGI(TAG,"%s notify=%d",channel==CHANNEL_NUS ? "NUS":"FFF",e->subscribe.cur_notify);
            if (route_subscribe(&route,channel,e->subscribe.cur_notify)) reset_a4();
            if (channel==CHANNEL_FFF && !e->subscribe.cur_notify) legacy_status=false;
            if (route.subscribed) ble_npl_callout_reset(&timer, pdMS_TO_TICKS(100));
        }
        break;
#ifndef CONFIG_BEAN_BLE_TEST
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
#endif
    }
    return 0;
}

// A new identity prevents reuse of 0.5.1's handles. Keep the factory-derived
// device name and persist the random static address across power cycles.
static void select_identity(void)
{
    const char *key=PROFILE_KEY;
    nvs_handle_t h;
    ble_addr_t id={0};
    size_t len=sizeof id.val;
    bool opened=nvs_open("bean",NVS_READWRITE,&h)==ESP_OK;
    bool loaded=opened && nvs_get_blob(h,key,id.val,&len)==ESP_OK &&
                len==sizeof id.val && (id.val[5]&0xc0)==0xc0;
    int rc=loaded ? ble_hs_id_set_rnd(id.val):BLE_HS_EINVAL;
    if (rc) {
        rc=ble_hs_id_gen_rnd(0,&id);
        if (!rc) rc=ble_hs_id_set_rnd(id.val);
        if (!rc && (!opened || nvs_set_blob(h,key,id.val,sizeof id.val)!=ESP_OK ||
                    nvs_commit(h)!=ESP_OK))
            ESP_LOGW(TAG,"BLE address not saved; scan again after reboot");
    }
    if (opened) nvs_close(h);
    addr_type=rc ? BLE_OWN_ADDR_PUBLIC:BLE_OWN_ADDR_RANDOM;
    if (rc) ESP_LOGW(TAG,"Static address failed (%d), using public address",rc);
    else ESP_LOGI(TAG,"BLE address %02X:%02X:%02X:%02X:%02X:%02X",
                  id.val[5],id.val[4],id.val[3],id.val[2],id.val[1],id.val[0]);
}

static void synced(void)
{
    select_identity();
    uint16_t rx=0, tx=0;
    const ble_uuid_t *gatt=BLE_UUID16_DECLARE(0x1801);
    if (ble_gatts_find_chr(&nus_service.u,&nus_rx.u,NULL,&rx) ||
        ble_gatts_find_chr(&nus_service.u,&nus_tx.u,NULL,&tx) ||
        !rx || !tx || tx!=nus_handle ||
        ble_gatts_find_chr(gatt,BLE_UUID16_DECLARE(0x2b29),NULL,NULL)!=BLE_HS_ENOENT ||
        ble_gatts_find_chr(gatt,BLE_UUID16_DECLARE(0x2a05),NULL,NULL)!=BLE_HS_ENOENT)
        ESP_LOGE(TAG,"Unexpected GATT database; check R5.3 build");
    else ESP_LOGI(TAG,"NUS ready: 6E400002 write=%u, 6E400003 notify=%u",rx,tx);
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
    ESP_LOGI(TAG,"R5.3 0.5.3 / SPI / eMMC / %s",PROFILE_NAME);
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
#ifndef CONFIG_BEAN_BLE_TEST
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
#endif
    ble_svc_gap_init();
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(name));
    ESP_ERROR_CHECK(ble_gatts_count_cfg(services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(services));
    ble_npl_callout_init(&timer, nimble_port_get_dflt_eventq(), tick, NULL);
    nimble_port_freertos_init(host);
}

