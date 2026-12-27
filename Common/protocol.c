#include "protocol.h"
#include <string.h>

_Static_assert(PACKET_MAX <= BEAN_SLOT && BEAN_SLOT % 4 == 0, "SPI DMA buffer");
bool valid_slot(const uint8_t *p, bool reply)
{
    size_t n=data_size(p);
    return p[0]==0xb5 && p[1]==0x62 && (p[2]&BEAN_REPLY)==(reply ? BEAN_REPLY:0)
        && n <= (reply ? VALUE_MAX : REQUEST_MAX)
        && get32(p+HEADER_SIZE+n)==bean_crc(p+2,n+4);
}

uint32_t bean_crc(const uint8_t *data, size_t n)
{
    return bean_crc_update(0,data,n);
}

uint32_t bean_crc_update(uint32_t previous,const uint8_t *data,size_t n)
{
    uint32_t crc = ~previous;
    while (n--) {
        crc ^= *data++;
        for (unsigned b=0; b<8; ++b)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}

size_t seal(uint8_t *raw, uint8_t op, uint8_t seq, size_t n)
{
    if (n > VALUE_MAX) return 0;
    raw[0] = 0xb5;
    raw[1] = 0x62;
    raw[2] = op;
    raw[3] = seq;
    raw[4] = (uint8_t)n;
    raw[5] = (uint8_t)(n >> 8);
    put32(raw + HEADER_SIZE + n, bean_crc(raw + 2, n + 4));
    return OVERHEAD + n;
}

bool feed(Decoder *d, uint8_t byte)
{
    uint8_t *p = d->raw;
    if (!d->used && byte != 0xb5) return false;
    if (d->used == 1 && byte != 0x62) {
        d->used = byte == 0xb5 ? 1 : 0;
        return false;
    }
    p[d->used++] = byte;
    if (d->used < HEADER_SIZE) return false;
    unsigned n = data_size(p);
    if (n > VALUE_MAX || (!(p[2] & BEAN_REPLY) && n > REQUEST_MAX)) {
        d->used = 0;
        return false;
    }
    if (d->used < OVERHEAD + n) return false;
    d->used = 0;
    return get32(p + HEADER_SIZE + n) == bean_crc(p + 2, n + 4);
}

static bool number(const uint8_t *s, size_t n, unsigned min, unsigned max)
{
    if (!n || n > 10) return false;
    uint64_t v = 0;
    for (size_t i=0; i<n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (s[i] - '0');
    }
    return v >= min && v <= max;
}

bool valid_command(const uint8_t *s, size_t n)
{
    return (n == 6 && !memcmp(s, "REC_ON", 6)) ||
           (n == 7 && !memcmp(s, "REC_OFF", 7)) ||
           (n == 9 && !memcmp(s, "POWER_OFF", 9)) ||
           (n >= 9 && n <= 10 && !memcmp(s, "VAD_DB:", 7) && number(s+7,n-7,30,100)) ||
           (n == 15 && !memcmp(s, "TIME:", 5) && number(s+5,n-5,1000000000,UINT32_MAX));
}

bool valid_request(const uint8_t *s, size_t n)
{
    if (n < 7 || n > REQUEST_MAX || (s[0] != 1 && s[0] != 2)) return false;
    if (s[0] == 1 && get32(s+3) != 0) return false;
    if (n == 7) return s[0] == 1;
    // AudioAPP filenames: numeric prefix, separator, basename and .wav.
    size_t i = 7;
    while (i<n && s[i]>='0' && s[i]<='9') ++i;
    if (i==7 || i+5>n || (s[i]!='-' && s[i]!='_')) return false;
    for (++i; i<n-4; ++i) {
        uint8_t c = s[i];
        if (!(c=='-' || c=='_' || c=='.' || (c>='0' && c<='9') ||
              (c>='a' && c<='z') || (c>='A' && c<='Z'))) return false;
    }
    return s[i]=='.' && (s[i+1]|32)=='w' && (s[i+2]|32)=='a' && (s[i+3]|32)=='v';
}
