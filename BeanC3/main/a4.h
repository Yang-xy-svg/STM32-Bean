#pragma once
#include "protocol.h"

typedef enum { SYNC_OFF, SYNC_ARMED, SYNC_CONNECT, SYNC_HEADER, SYNC_DATA,
               SYNC_CRC, SYNC_ACK, SYNC_DONE, SYNC_FINAL } SyncPhase;

typedef struct {
    SyncPhase phase;
    bool automatic;
    unsigned retries;
    uint32_t seq, crc, dock_seq;
    int64_t next_check, deadline;
    uint8_t io[VALUE_MAX];
    size_t sent, used;
} A4Sync;

// All state belongs to one connection on the NimBLE host thread.
typedef struct {
    uint8_t bytes[VALUE_MAX], block[VALUE_MAX];
    size_t used, sent;
    char file[32];
    bool list_first, disconnect, bound, agntora;
    uint32_t total, offset;
    bool prepared, sending, listing, wifi, ending;
    uint8_t state;
    bool known, sync_preempted;
    bool capacity_pending;
    uint8_t next_capacity[8];
    A4Sync sync;
} A4;

typedef struct {
    uint8_t data[REQUEST_MAX];
    size_t len;
    bool optional_zero;
    int64_t time_us;
} A4Input;

// One write per frame, or a long frame split across multiple ATT writes.
// Returns -1 for invalid data, 0 for a fragment, 1 for a handled frame.
int a4_input(A4 *s,A4Input *in,const uint8_t *p,size_t n,int64_t now);

bool a4_write(A4 *s, const uint8_t *p, size_t n);
void a4_reply_sent(A4 *s);
void a4_step(A4 *s);
void a4_poll(A4 *s);
enum { A4_NAME_BYTES=64 };
bool a4_valid_name(const uint8_t *p,size_t n);
size_t a4_advertised_len(const uint8_t *p,size_t n);
bool a4_set_name(const uint8_t *p,size_t n);
bool a4_ap(bool enable);
bool a4_agntora_ap(void);
bool a4_ap_active(void);
bool a4_tcp_ready(void);
int a4_send_tcp(const uint8_t *p,size_t n);
void a4_stop_tcp(void);
enum { SYNC_KEY_LEN=24 };
unsigned a4_session_ap(uint8_t *key);
int a4_recv_tcp(uint8_t *p,size_t n);
void a4_wifi_idle(int64_t now,bool busy);
bool a4_sync_command(A4 *s,uint8_t mode);
unsigned a4_sync_tick(A4 *s,int64_t now);
size_t a4_fetch(A4 *s,const char *name,uint32_t offset);
void a4_reply(A4 *s,uint8_t op,const void *data,size_t n,bool end);
