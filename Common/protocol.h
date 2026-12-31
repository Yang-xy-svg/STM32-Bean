#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum {
    BEAN_SLOT = 512, BEAN_STATUS = 1, BEAN_CONTROL = 2, BEAN_FILE = 3,
    BEAN_A4 = 4, BEAN_PAIR = 5, BEAN_REPLY = 0x80, REQUEST_MAX = 87, VALUE_MAX = 495,
    HEADER_SIZE = 6, OVERHEAD = 10, PACKET_MAX = VALUE_MAX + OVERHEAD
};

// Bean-only A4 extension. GET = "BV" + version, SET appends dB and seconds.
enum { BEAN_VAD = 0xf7, BEAN_VAD_VERSION = 1 };
static inline bool valid_vad(unsigned db, unsigned seconds) {
    return db >= 30 && db <= 100 && seconds >= 1 && seconds <= 30;
}
static inline bool valid_vad_request(const uint8_t *p, size_t n) {
    return (n == 3 || n == 5) && p[0] == 'B' && p[1] == 'V' &&
           p[2] == BEAN_VAD_VERSION && (n == 3 || valid_vad(p[3],p[4]));
}

typedef struct {
    uint8_t raw[PACKET_MAX];
    size_t used;
} Decoder;

static inline uint32_t get32(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
static inline void put32(uint8_t *p, uint32_t x) {
    for (unsigned i=0; i<4; ++i) p[i] = (uint8_t)(x >> (8*i));
}
static inline unsigned data_size(const uint8_t *p) {
    return p[4] | ((unsigned)p[5]<<8);
}

uint32_t bean_crc_update(uint32_t previous,const uint8_t *data,size_t n);
uint32_t bean_crc(const uint8_t *data, size_t n);
// Fill payload at raw + HEADER_SIZE first. Returns total packet length.
size_t seal(uint8_t *raw, uint8_t op, uint8_t seq, size_t n);
bool feed(Decoder *decoder, uint8_t byte);
bool valid_command(const uint8_t *s, size_t n);
bool valid_request(const uint8_t *s, size_t n);
bool valid_slot(const uint8_t *p, bool reply);
