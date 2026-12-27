#pragma once
#include "protocol.h"

// All state belongs to one authenticated connection on the NimBLE host thread.
typedef struct {
    uint8_t bytes[VALUE_MAX], block[VALUE_MAX];
    size_t used, sent;
    char file[32], cursor[32];
    uint32_t total, offset;
    bool prepared, sending, listing, wifi, ending;
    uint8_t state;
    bool known;
} A4;

typedef struct {
    uint8_t data[REQUEST_MAX];
    size_t len;
    int64_t time_us;
} A4Input;

// One write per frame, or a long frame split across multiple ATT writes.
// Returns -1 for invalid data, 0 for a fragment, 1 for a handled frame.
int a4_input(A4 *s,A4Input *in,const uint8_t *p,size_t n,int64_t now);

bool a4_write(A4 *s, const uint8_t *p, size_t n);
void a4_step(A4 *s);
void a4_poll(A4 *s);
bool a4_set_name(const uint8_t *p,size_t n);
bool a4_ap(bool enable);
bool a4_tcp_ready(void);
int a4_send_tcp(const uint8_t *p,size_t n);
void a4_stop_tcp(void);
