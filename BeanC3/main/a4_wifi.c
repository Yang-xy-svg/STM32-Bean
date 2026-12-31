#include "a4.h"
#include "sdkconfig.h"

#ifdef CONFIG_BEAN_A4_WIFI
#include "esp_wifi.h"
#include "esp_random.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include <errno.h>
#include <string.h>

// Serialized by the NimBLE host. Never wait for a station or for socket space.
static int server=-1,client=-1;
static bool initialized,started;
static esp_netif_t *ap_interface;
static int64_t last_progress,ap_activity;

void a4_stop_tcp(void)
{
    if (client>=0) close(client);
    client=-1;
}

static bool nonblock(int fd)
{
    return fcntl(fd,F_SETFL,O_NONBLOCK)==0;
}

bool a4_tcp_ready(void)
{
    if (server<0) return false;
    if (client<0) {
        client=accept(server,NULL,NULL);
        if (client<0) return false;
        if (!nonblock(client)) { a4_stop_tcp(); return false; }
    }
    last_progress=esp_timer_get_time();
    return true;
}

int a4_send_tcp(const uint8_t *p,size_t n)
{
    if (client<0 || esp_timer_get_time()-last_progress>10000000) return -1;
    int k=send(client,p,n,MSG_DONTWAIT);
    if (k>0) { last_progress=esp_timer_get_time(); return k; }
    return k<0 && (errno==EAGAIN || errno==EWOULDBLOCK) ? 0:-1;
}

int a4_recv_tcp(uint8_t *p,size_t n)
{
    if (client<0) return -1;
    int k=recv(client,p,n,MSG_DONTWAIT);
    if (k>0) { last_progress=esp_timer_get_time(); return k; }
    return k<0 && (errno==EAGAIN || errno==EWOULDBLOCK) ? 0:-1;
}

// The Android native service sends CONNECT to a fixed host and port.
// Legacy FFF0 and E0 clients continue to use the original private subnet.
static bool configure_network(bool agntora)
{
    esp_netif_ip_info_t info={0};
    info.ip.addr=agntora ? ESP_IP4TOADDR(192,168,1,80):ESP_IP4TOADDR(192,168,4,1);
    info.gw=info.ip;
    info.netmask.addr=ESP_IP4TOADDR(255,255,255,0);
    esp_err_t rc=esp_netif_dhcps_stop(ap_interface);
    if (rc!=ESP_OK && rc!=ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) return false;
    if (esp_netif_set_ip_info(ap_interface,&info)!=ESP_OK) return false;
    return esp_netif_dhcps_start(ap_interface)==ESP_OK;
}

static bool open_ap(bool enable,const uint8_t *key,bool agntora)
{
    if (!enable) {
        a4_stop_tcp();
        if (server>=0) close(server);
        server=-1;
        if (started && esp_wifi_stop()!=ESP_OK) return false;
        started=false;
        return true;
    }
    ap_activity=esp_timer_get_time();
    if (server>=0) return !key;
    const uint16_t port=agntora ? 5000:CONFIG_BEAN_A4_PORT;
    if (!CONFIG_BEAN_A4_PORT) return false;
    wifi_config_t cfg={.ap={.ssid="HFTC_AP",.channel=1,.max_connection=1,
                            .authmode=WIFI_AUTH_WPA2_PSK}};
    esp_err_t r;
    if (key) memcpy(cfg.ap.password,key,SYNC_KEY_LEN);
    else {
        nvs_handle_t h;
        if (nvs_open("bean",NVS_READONLY,&h)!=ESP_OK) return false;
        size_t size=sizeof cfg.ap.password;
        r=nvs_get_str(h,"ap_psk",(char *)cfg.ap.password,&size);
        if (r==ESP_OK && agntora) {
            // Optional factory-provisioned SSID. Never default to an open AP.
            size_t len=sizeof cfg.ap.ssid;
            esp_err_t ssid=nvs_get_str(h,"app_ssid",(char *)cfg.ap.ssid,&len);
            if (ssid!=ESP_ERR_NVS_NOT_FOUND && (ssid!=ESP_OK || len<2)) r=ESP_FAIL;
        }
        nvs_close(h);
        if (r!=ESP_OK || size<9) return false;
    }
    if (!initialized) {
        if (esp_netif_init()!=ESP_OK) return false;
        r=esp_event_loop_create_default();
        if (r!=ESP_OK && r!=ESP_ERR_INVALID_STATE) return false;
        if (!ap_interface) ap_interface=esp_netif_create_default_wifi_ap();
        if (!ap_interface) return false;
        wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&init)!=ESP_OK) return false;
        initialized=true;
    }
    if (!configure_network(agntora) ||
        esp_wifi_set_storage(WIFI_STORAGE_RAM)!=ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_AP)!=ESP_OK ||
        esp_wifi_set_config(WIFI_IF_AP,&cfg)!=ESP_OK || esp_wifi_start()!=ESP_OK) return false;
    started=true;
    // Cap the first-board SoftAP at 14 dBm. This is RF power, not a
    // guarantee of peak current at the dock. Keep the IDF PHY limit too.
    if (esp_wifi_set_max_tx_power(56)!=ESP_OK) {
        a4_ap(false);
        return false;
    }
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(port),
                              .sin_addr.s_addr=htonl(INADDR_ANY)};
    server=socket(AF_INET,SOCK_STREAM,0);
    int reuse=1;
    if (server>=0) setsockopt(server,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof reuse);
    if (server<0 || !nonblock(server) || bind(server,(struct sockaddr *)&addr,sizeof addr)<0 ||
        listen(server,1)<0) { a4_ap(false); return false; }
    return true;
}
bool a4_ap(bool enable) { return open_ap(enable,NULL,false); }
bool a4_agntora_ap(void) { return open_ap(true,NULL,true); }
bool a4_ap_active(void) { return started; }

unsigned a4_session_ap(uint8_t *key)
{
    if (!a4_ap(false)) return 0;
    // BLE is active. Only the authenticated subscriber receives this session key.
    uint8_t random[SYNC_KEY_LEN/2];
    esp_fill_random(random,sizeof random);
    for (unsigned i=0;i<sizeof random;i++) {
        key[2*i]="0123456789abcdef"[random[i]>>4];
        key[2*i+1]="0123456789abcdef"[random[i]&15];
    }
    return open_ap(true,key,false) ? CONFIG_BEAN_A4_PORT:0;
}

void a4_wifi_idle(int64_t now,bool busy)
{
    if (busy) ap_activity=now;
    else if (started && (server<0 || now-ap_activity>=60000000)) a4_ap(false);
}
#else
int a4_recv_tcp(uint8_t *p,size_t n) { (void)p; (void)n; return -1; }
unsigned a4_session_ap(uint8_t *key) { (void)key; return 0; }
void a4_wifi_idle(int64_t now,bool busy) { (void)now; (void)busy; }
bool a4_ap(bool enable) { return !enable; }
bool a4_agntora_ap(void) { return false; }
bool a4_ap_active(void) { return false; }
bool a4_tcp_ready(void) { return false; }
int a4_send_tcp(const uint8_t *p,size_t n) { (void)p; (void)n; return -1; }
void a4_stop_tcp(void) {}
#endif
