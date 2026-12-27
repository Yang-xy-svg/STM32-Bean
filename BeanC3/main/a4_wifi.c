#include "a4.h"
#include "sdkconfig.h"

#ifdef CONFIG_BEAN_A4_WIFI
#include "esp_wifi.h"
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
static int64_t last_progress;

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

bool a4_ap(bool enable)
{
    if (!enable) {
        a4_stop_tcp();
        if (server>=0) close(server);
        server=-1;
        if (started && esp_wifi_stop()!=ESP_OK) return false;
        started=false;
        return true;
    }
    if (server>=0) return true;
    if (!CONFIG_BEAN_A4_PORT) return false;
    wifi_config_t cfg={.ap={.ssid="HFTC_AP",.channel=1,.max_connection=1,
                            .authmode=WIFI_AUTH_WPA2_PSK}};
    nvs_handle_t h;
    if (nvs_open("bean",NVS_READONLY,&h)!=ESP_OK) return false;
    size_t size=sizeof cfg.ap.password;
    esp_err_t r=nvs_get_str(h,"ap_psk",(char *)cfg.ap.password,&size);
    nvs_close(h);
    if (r!=ESP_OK || size<9) return false;
    if (!initialized) {
        if (esp_netif_init()!=ESP_OK) return false;
        r=esp_event_loop_create_default();
        if (r!=ESP_OK && r!=ESP_ERR_INVALID_STATE) return false;
        if (!esp_netif_create_default_wifi_ap()) return false;
        wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&init)!=ESP_OK) return false;
        initialized=true;
    }
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM)!=ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_AP)!=ESP_OK ||
        esp_wifi_set_config(WIFI_IF_AP,&cfg)!=ESP_OK || esp_wifi_start()!=ESP_OK) return false;
    started=true;
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(CONFIG_BEAN_A4_PORT),
                              .sin_addr.s_addr=htonl(INADDR_ANY)};
    server=socket(AF_INET,SOCK_STREAM,0);
    if (server<0 || !nonblock(server) || bind(server,(struct sockaddr *)&addr,sizeof addr)<0 ||
        listen(server,1)<0) { a4_ap(false); return false; }
    return true;
}
#else
bool a4_ap(bool enable) { return !enable; }
bool a4_tcp_ready(void) { return false; }
int a4_send_tcp(const uint8_t *p,size_t n) { (void)p; (void)n; return -1; }
void a4_stop_tcp(void) {}
#endif
