#include "a4.h"
#include "bridge.h"
#include "bean_wav.h"
#ifndef BEAN_TEST_DISK
#include "sdkconfig.h"
#endif
#include <string.h>
#include <stdio.h>

// V1.5 F6 counts Unicode scalar values, not UTF-8 octets. Reject malformed
// sequences, surrogates, overlong forms, control characters and embedded NUL.
bool a4_valid_name(const uint8_t *p,size_t n)
{
    if (!n || n>A4_NAME_BYTES) return false;
    unsigned chars=0;
    for (size_t i=0;i<n;) {
        unsigned c=p[i++], extra;
        if (++chars>16) return false;
        if (c<0x80) {
            if (c<0x20 || c==0x7f) return false;
            continue;
        }
        if (c<0xc2 || c>0xf4) return false;
        if (c<0xe0) { extra=1; c&=31; }
        else if (c<0xf0) { extra=2; c&=15; }
        else { extra=3; c&=7; }
        if (n-i<extra) return false;
        for (unsigned j=0;j<extra;j++) {
            if ((p[i]&0xc0)!=0x80) return false;
            c=(c<<6)|(p[i++]&63);
        }
        if ((extra==2 && c<0x800) || (extra==3 && c<0x10000) ||
            (c>=0xd800 && c<=0xdfff) || c>0x10ffff || c<0xa0) return false;
    }
    return true;
}

size_t a4_advertised_len(const uint8_t *p,size_t n)
{
    if (n<=22) return n; // Preserve the previous UTF-8 name limit in scan responses.
    size_t i=22;
    while (i && (p[i]&0xc0)==0x80) --i;
    return i;
}

static void be32(uint8_t *p,uint32_t v)
{
    for (int i=3;i>=0;--i,v>>=8) p[i]=(uint8_t)v;
}

static uint32_t from_be(const uint8_t *p)
{
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}

void a4_reply(A4 *s,uint8_t op,const void *data,size_t n,bool end)
{
    uint8_t h[]={0xff,0x55,0xaa,(uint8_t)n,op};
    memcpy(s->bytes,h,5);
    if (n) memcpy(s->bytes+5,data,n);
    s->sent=0;
    s->used=n+5;
    if (end) {
        h[3]=0; h[4]=0x2f;
        memcpy(s->bytes+s->used,h,5);
        s->used+=5;
    }
}

static void code(A4 *s,uint8_t op,uint8_t value)
{
    a4_reply(s,op,&value,1,false);
}

static bool capacity(uint8_t *buf,uint8_t out[8])
{
    const uint8_t op=0x2e;
    if (bridge_a4(&op,1,buf)!=9 || buf[0]) return false;
    be32(out,get32(buf+1));
    be32(out+4,get32(buf+5));
    return true;
}

void a4_reply_sent(A4 *s)
{
    s->sent=s->used=0;
    if (s->capacity_pending) {
        s->capacity_pending=false;
        a4_reply(s,0x2e,s->next_capacity,8,true);
    }
}

// The A4 root is virtual. Never expose other TF directories or .tmp files.
static bool path_name(const uint8_t *p,size_t n,char *name)
{
    if (n<3 || memcmp(p,"0:/",3)) return false;
    p+=3; n-=3;
    if (n>=5 && !memcmp(p,"BEAN/",5)) { p+=5; n-=5; }
    if (n<24 || n>28 || memcmp(p+10,"-tf-",4) || memcmp(p+n-4,".wav",4)) return false;
    for (size_t i=0;i<n-4;i++)
        if ((i<10 || i>=14) && (p[i]<'0' || p[i]>'9')) return false;
    memcpy(name,p,n);
    name[n]=0;
    return true;
}

// Check the index and reserved byte of each ADPCM block that intersects
// the returned slice. TCP resume can start at any byte, even between them.
static bool audio_slice_ok(const uint8_t *data,size_t n,uint32_t offset,uint32_t total)
{
    if (!n || offset>=total || n>total-offset) return false;
    if (!offset && !bean_wav_header_ok(data,n,total)) return false;
    for (unsigned i=2;i<=3;i++) {
        uint32_t first=IMA_HEADER+i;
        size_t k=offset<=first ? first-offset : (IMA_BLOCK-(offset-first)%IMA_BLOCK)%IMA_BLOCK;
        for (;k<n;k+=IMA_BLOCK)
            if (data[k]>(i==2 ? 88u:0u)) return false;
    }
    return true;
}

size_t a4_fetch(A4 *s,const char *name,uint32_t offset)
{
    uint8_t req[REQUEST_MAX]={2};
    s->block[0]=1;
    size_t len=strlen(name);
    put32(req+3,offset);
    memcpy(req+7,name,len);
    size_t n=bridge_file(req,len+7,s->block);
    if (n<15 || s->block[0] || get32(s->block+3)!=offset ||
        !audio_slice_ok(s->block+15,n-15,offset,get32(s->block+7))) return 0;
    return n;
}

static bool start_file(A4 *s,const char *name,uint8_t op,uint32_t offset)
{
    bool ble=op==7 || op==8;
    s->prepared=false;
    s->block[0]=1;
    size_t n=a4_fetch(s,name,0);
    if (!n) {
        if (!ble) a4_stop_tcp();
        if (s->block[0]==6) a4_reply(s,0x0b,NULL,0,false);
        else code(s,op,s->block[0]==2 ? 2:1);
        return true;
    }
    uint32_t total=get32(s->block+7);
    if (offset>=total) {
        // Agntora discards stale checkpoints only on the explicit 08/01 reply.
        if (op==8) { code(s,op,1); return true; }
        if (!ble) a4_stop_tcp();
        return false;
    }
    strcpy(s->file,name);
    s->total=total;
    s->offset=offset;
    if (ble) {
        s->prepared=true;
        uint8_t size[4];
        be32(size,total);
        a4_reply(s,0x2d,size,4,false);
    } else {
        s->sending=s->wifi=true;
    }
    return true;
}

static void cancel(A4 *s)
{
    if (s->wifi) a4_stop_tcp();
    s->capacity_pending=false;
    s->prepared=s->listing=s->sending=s->wifi=s->ending=false;
    s->sent=s->used=0;
}

bool a4_write(A4 *s,const uint8_t *p,size_t n)
{
    if (s->disconnect || s->sync_preempted || n<5 || memcmp(p,"\xff\x55\xaa",3)) return false;
    size_t len=p[3];
    uint8_t op=p[4];
    // Android's native transfer sends the workbook START with or without a final zero.
    if ((n==6 || (n==7 && !p[6])) && !memcmp(p+3,"\x02\x00\x08",3)) { op=8; len=0; }
    else if (n==6 && !memcmp(p+3,"\x00\x05\x00",3)) len=0;
    else if (n!=5+len) return false;
    p+=5;
#ifdef CONFIG_BEAN_BLE_TEST
    // Never start Wi-Fi or disclose session credentials on an open link.
    if (op==0xe0 || op==0x21 || op==0x43 || op==0x46) return false;
#endif
    if (op==0xe0 && len==1) return a4_sync_command(s,p[0]);
    if (s->sync.phase!=SYNC_OFF) {
        if (!len && op==0x23) return a4_sync_command(s,0);
        if (s->sync.phase!=SYNC_ARMED && (op!=0x1b || len)) return false;
        if (s->sync.phase==SYNC_ARMED &&
            (op==7 || op==8 || op==0x21 || op==0x43 || op==0x46)) return false;
    }
    if (!len && (op==0x48 || op==0x47 || op==0x23)) {
        if ((op==0x48 && !s->wifi) || (op!=0x48 && s->wifi)) cancel(s);
        else if (s->used || s->sending || s->listing) return false;
        if (op==0x23) {
            uint8_t ok=a4_ap(false);
            a4_reply(s,op,&ok,1,true);
        } else a4_reply(s,op,NULL,0,false);
        return true;
    }
    uint8_t req[REQUEST_MAX]={op},buf[VALUE_MAX];
    if (!len && op==0x1b && (s->sending || s->listing)) {
        // Commit REC_ON before cancelling a transfer. A partial BLE list
        // frame or raw WAV cannot be followed by a command on the same link.
        if (bridge_a4(req,1,buf)!=1 || buf[0]) return false;
        bool partial=!s->wifi && (s->sending || s->sent!=0);
        cancel(s);
        s->known=true;
        s->state=1;
        if (partial) s->disconnect=true;
        else a4_reply(s,op,NULL,0,false);
        return true;
    }
    // A second GATT write can arrive before the first notification drains.
    // Only queue a real capacity reply behind a complete battery response.
    if (!len && op==0x2e && s->used==12 && !s->sending && !s->listing &&
        !s->wifi && !s->capacity_pending &&
        !memcmp(s->bytes,"\xff\x55\xaa\x02\x01",5)) {
        s->capacity_pending=capacity(buf,s->next_capacity);
        return s->capacity_pending;
    }
    if (s->used || s->sending || s->listing) return false;
    char name[32];
    // With a path, 08 prepares BLE resume. Empty 08 starts the prepared transfer.
    bool resume=op==8 && len!=0;
    size_t suffix=(op==0x46 || resume) ? 4:0;
    bool path_op=op==7 || resume || op==0x12 || op==0x43 || op==0x46;
    if (resume) s->prepared=false;
    if (path_op && (len<suffix || !path_name(p,len-suffix,name))) return false;
    if ((op==8 && !len && s->prepared) || (op==0x21 && !len) || op==0x43 || op==0x46) {
        uint8_t admission=0x0b;
        if (bridge_a4(&admission,1,buf)!=2 || buf[0] || buf[1]>1) return false;
        if (buf[1]) {
            s->prepared=false;
            a4_reply(s,0x0b,NULL,0,false);
            return true;
        }
    }
    if (path_op) {
        if ((op==0x43 || op==0x46) && !a4_tcp_ready()) return false;
        if (resume) return start_file(s,name,op,from_be(p+len-4));
        if (op!=0x12) return start_file(s,name,op,suffix ? get32(p+len-4):0);
        memcpy(req+1,name,strlen(name));
        if (bridge_a4(req,strlen(name)+1,buf)!=1 || buf[0]) return false;
        if (!strcmp(name,s->file)) s->prepared=false;
        a4_reply(s,op,NULL,0,false);
        return true;
    }
    if (op==BEAN_VAD) {
        if (!valid_vad_request(p,len)) return false;
        memcpy(req+1,p,len);
        if (bridge_a4(req,len+1,buf)!=3 || buf[0] || !valid_vad(buf[1],buf[2])) return false;
        const uint8_t reply[]={'B','V',BEAN_VAD_VERSION,buf[1],buf[2]};
        a4_reply(s,op,reply,sizeof reply,false);
        return true;
    }
    if (op==0xf6) {
        if (!a4_valid_name(p,len) || !a4_set_name(p,len)) return false;
        code(s,op,1);
        return true;
    }
    if (op==0x13) {
        if (len!=4) return false;
        put32(req+1,from_be(p));
        if (bridge_a4(req,5,buf)!=1 || buf[0]) return false;
        a4_reply(s,op,NULL,0,true);
        return true;
    }
    if (op==0x30 && len==1 && p[0]<=1) {
        req[1]=p[0];
        if (bridge_a4(req,2,buf)!=1 || buf[0]) return false;
        if (p[0]) {
            s->known=true; s->state=1;
            a4_reply(s,0x1b,NULL,0,false);
        }
        return true;
    }
    if (len) return false;
    switch (op) {
    case 1:
        if (bridge_a4(req,1,buf)!=3 || buf[0] || buf[1]>100 || buf[2]>2) return false;
        a4_reply(s,op,buf+1,2,true);
        break;
    case 5:
        s->list_first=true;
        s->listing=true;
        break;
    case 8:
        if (!s->prepared) return false;
        s->prepared=false;
        s->sending=true;
        break;
    case 0x17: {
        static const char version[]="Bean-A4-0.5.3";
        a4_reply(s,op,version,sizeof version-1,true);
        break;
    }
    case 0x21: {
        uint8_t ok=s->agntora ? a4_agntora_ap():a4_ap(true);
        a4_reply(s,op,&ok,1,true);
        break;
    }
    case 0x2e:
        if (!capacity(buf,req)) return false;
        a4_reply(s,op,req,8,true);
        break;
    case 0x1a:
        if (bridge_a4(req,1,buf)!=2 || buf[0]) return false;
        s->known=true; s->state=buf[1];
        code(s,op,s->state);
        break;
    case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
        if (bridge_a4(req,1,buf)!=1 || buf[0]) return false;
        if (s->sync.phase>SYNC_ARMED) {
            a4_ap(false);
            s->sync_preempted=true;
            s->sync.phase=SYNC_OFF;
        }
        s->known=true;
        s->state=op==0x1c ? 2 : (op==0x1d || op==0x1e) ? 0:1;
        s->prepared=false;
        a4_reply(s,op,NULL,0,false);
        break;
    default: return false;
    }
    return true;
}

int a4_input(A4 *s,A4Input *in,const uint8_t *p,size_t n,int64_t now)
{
    if (now-in->time_us>1500000) { in->len=0; in->optional_zero=false; }
    // LIST and START may each have one optional trailing zero in its own ATT write.
    if (in->optional_zero) {
        in->optional_zero=false;
        if (n==1 && !p[0]) return 0;
    }
    if (!n || n>sizeof in->data-in->len) { in->len=0; return -1; }
    memcpy(in->data+in->len,p,n);
    size_t total=in->len+n;
    in->len=0;
    if (memcmp(in->data,"\xff\x55\xaa",total<3 ? total:3)) return -1;
    if (total>=5) {
        size_t expected=5u+in->data[3];
        if (expected>sizeof in->data) return -1;
        if (total>=expected || (total==6 && !memcmp(in->data+3,"\x02\x00\x08",3)))
        {
            if (!a4_write(s,in->data,total)) return -1;
            in->optional_zero=(total==5 && in->data[4]==5) ||
                              (total==6 && !memcmp(in->data+3,"\x02\x00\x08",3));
            in->time_us=now;
            return 1;
        }
    }
    in->len=total; in->time_us=now;
    return 0;
}

static bool file_line(A4 *s,const char *name,uint32_t bytes,uint32_t seconds)
{
    char line[96];
    int k=snprintf(line,sizeof line,"0:/%s -%lu B -%lu s\r\n",name,
                   (unsigned long)bytes,(unsigned long)seconds);
    if (k<=0 || k>=(int)sizeof line) return false;
    a4_reply(s,5,line,(size_t)k,false);
    return true;
}

static void list_next(A4 *s)
{
    uint8_t req[]={5,s->list_first ? 1:0};
    size_t n=bridge_a4(req,sizeof req,s->block);
    s->list_first=false;
    if (n==1 && s->block[0]==1) {
        s->listing=false;
        a4_reply(s,0x2f,NULL,0,false);
        return;
    }
    if (n>=33 && n<=37 && s->block[0]==0) {
        s->block[n]=0;
        if (file_line(s,(const char *)s->block+9,get32(s->block+1),get32(s->block+5))) return;
    }
    s->listing=false;
    code(s,5,1);
}

// A4 V1.5 uses an unescaped WAV stream. After the size is announced, any
// in-band error bytes would be mistaken for audio by a length-based reader.
// Invalidate the link on an involuntary interruption; never send 09 for it.
static void abort_raw(A4 *s)
{
    cancel(s);
    s->disconnect=true;
}

// Advance only after the previous bytes were accepted by the transport.
void a4_step(A4 *s)
{
    if (s->used) return;
    if (s->listing) { list_next(s); return; }
    if (!s->sending) return;
    if (s->ending) { cancel(s); return; }
    if (s->offset==s->total) {
        if (s->wifi) {
            const char finish[]="sendfile finish!";
            memcpy(s->bytes,finish,sizeof finish-1);
            s->used=sizeof finish-1;
            s->ending=true;
        } else {
            s->sending=false;
            a4_reply(s,9,NULL,0,false);
        }
        return;
    }
    size_t n=a4_fetch(s,s->file,s->offset);
    if (!n || get32(s->block+7)!=s->total) {
        if (s->wifi) {
            const char failure[]="sendfile failure!";
            memcpy(s->bytes,failure,sizeof failure-1);
            s->used=sizeof failure-1;
            s->ending=true;
            return;
        }
        abort_raw(s);
        return;
    }
    memcpy(s->bytes,s->block+15,n-15);
    s->sent=0; s->used=n-15;
    s->offset+=(uint32_t)(n-15);
}

void a4_poll(A4 *s)
{
    if (s->used || s->listing || s->sending || s->disconnect) return;
    uint8_t op[]={0x30,0xa4,0},buf[VALUE_MAX];
    // The legacy 21 AP can outlive a TCP transfer. Recheck power while
    // idle too, without making any extra SPI calls when Wi-Fi is off.
    if (s->sync.phase==SYNC_OFF && a4_ap_active()) {
        uint8_t check=0x0b;
        if (bridge_a4(&check,1,buf)!=2 || buf[0] || buf[1]) a4_ap(false);
    }
#ifdef CONFIG_BEAN_A4_PASTE_KEYS
    op[2]=1;
#endif
    if (s->bound) op[1]=0xa5;
    size_t n=bridge_a4(op,sizeof op,buf);
    if (n<3 || buf[0]) return;
    s->bound=true;
    if (buf[1]==0x30) a4_reply(s,0x30,NULL,0,false);
    else if (buf[1]==0x45 && n==4) code(s,0x45,buf[3]);
    else if (buf[1]==0x1b) a4_reply(s,0x1b,NULL,0,false);
    else if ((buf[1]==0x1d || (s->known && s->state && !buf[2])) && n>=35 && n<=39) {
        buf[n]=0;
        if (file_line(s,(const char *)buf+11,get32(buf+3),get32(buf+7))) {
            memmove(s->bytes+5,s->bytes,s->used);
            memcpy(s->bytes,"\xff\x55\xaa\x00\x1d",5);
            memcpy(s->bytes+5+s->used,"\xff\x55\xaa\x00\x2f",5);
            s->used+=10;
        }
    }
    else if (s->known && s->state!=buf[2]) {
        if (!buf[2]) code(s,0x1a,0);
        else a4_reply(s,buf[2]==2 ? 0x1c : s->state==2 ? 0x1f:0x1b,NULL,0,false);
    }
    s->state=buf[2]; s->known=true;
}
