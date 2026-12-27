#include "a4.h"
#include "bridge.h"
#include <string.h>
#include <stdio.h>

static void be32(uint8_t *p,uint32_t v)
{
    for (int i=3;i>=0;--i,v>>=8) p[i]=(uint8_t)v;
}

static uint32_t from_be(const uint8_t *p)
{
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}

static void reply(A4 *s,uint8_t op,const void *data,size_t n,bool end)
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
    reply(s,op,&value,1,false);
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

static size_t fetch(A4 *s,bool list,const char *name,uint32_t offset)
{
    uint8_t req[REQUEST_MAX]={list ? 1:2};
    size_t len=strlen(name);
    put32(req+3,offset);
    memcpy(req+7,name,len);
    size_t n=bridge_file(req,len+7,s->block);
    if (n<15 || get32(s->block+3)!=offset) return 0;
    return n;
}

static bool start_file(A4 *s,const char *name,uint8_t op,uint32_t offset)
{
    s->prepared=false;
    s->block[0]=1;
    size_t n=fetch(s,false,name,0);
    if (n<75 || s->block[0] || memcmp(s->block+15,"RIFF",4)) {
        code(s,op,s->block[0]==2 ? 2:1);
        return true;
    }
    uint32_t total=get32(s->block+7);
    if (offset>=total) return false;
    strcpy(s->file,name);
    s->total=total;
    s->offset=offset;
    if (op==7) {
        s->prepared=true;
        uint8_t size[4];
        be32(size,total);
        reply(s,0x2d,size,4,false);
    } else {
        s->sending=s->wifi=true;
    }
    return true;
}

static void cancel(A4 *s)
{
    if (s->wifi) a4_stop_tcp();
    s->prepared=s->listing=s->sending=s->wifi=s->ending=false;
    s->sent=s->used=0;
}

bool a4_write(A4 *s,const uint8_t *p,size_t n)
{
    if (n<5 || memcmp(p,"\xff\x55\xaa",3)) return false;
    size_t len=p[3];
    uint8_t op=p[4];
    // V1.5 rows 7 and 11 include these two noncanonical requests.
    if (n==6 && !memcmp(p+3,"\x02\x00\x08",3)) { op=8; len=0; }
    else if (n==6 && !memcmp(p+3,"\x00\x05\x00",3)) len=0;
    else if (n!=5+len) return false;
    p+=5;
    if (!len && (op==0x48 || op==0x47 || op==0x23)) {
        if ((op==0x48 && !s->wifi) || (op!=0x48 && s->wifi)) cancel(s);
        else if (s->used || s->sending || s->listing) return false;
        if (op==0x23) {
            uint8_t ok=a4_ap(false);
            reply(s,op,&ok,1,true);
        } else reply(s,op,NULL,0,false);
        return true;
    }
    if (s->used || s->sending || s->listing) return false;
    uint8_t req[REQUEST_MAX]={op},buf[VALUE_MAX];
    char name[32];
    if (op==7 || op==0x12 || op==0x43 || op==0x46) {
        size_t suffix=op==0x46 ? 4:0;
        if (len<suffix || !path_name(p,len-suffix,name)) return false;
        if ((op==0x43 || op==0x46) && !a4_tcp_ready()) return false;
        if (op!=0x12) return start_file(s,name,op,suffix ? get32(p+len-4):0);
        memcpy(req+1,name,strlen(name));
        if (bridge_a4(req,strlen(name)+1,buf)!=1 || buf[0]) return false;
        if (!strcmp(name,s->file)) s->prepared=false;
        reply(s,op,NULL,0,false);
        return true;
    }
    if (op==0xf6) {
        if (!len || len>16 || memchr(p,0,len) || !a4_set_name(p,len)) return false;
        code(s,op,1);
        return true;
    }
    if (op==0x13) {
        if (len!=4) return false;
        put32(req+1,from_be(p));
        if (bridge_a4(req,5,buf)!=1 || buf[0]) return false;
        reply(s,op,NULL,0,true);
        return true;
    }
    if (op==0x30 && len==1 && p[0]<=1) {
        req[1]=p[0];
        if (bridge_a4(req,2,buf)!=1 || buf[0]) return false;
        if (p[0]) {
            s->known=true; s->state=1;
            reply(s,0x1b,NULL,0,false);
        }
        return true;
    }
    if (len) return false;
    switch (op) {
    case 5:
        s->cursor[0]=0;
        s->listing=true;
        break;
    case 8:
        if (!s->prepared) return false;
        s->prepared=false;
        s->sending=true;
        break;
    case 0x17:
        reply(s,op,"Bean-A4-0.1",11,true);
        break;
    case 0x21: {
        uint8_t ok=a4_ap(true);
        reply(s,op,&ok,1,true);
        break;
    }
    case 0x2e:
        if (bridge_a4(req,1,buf)!=9 || buf[0]) return false;
        be32(req,get32(buf+1));
        be32(req+4,get32(buf+5));
        reply(s,op,req,8,true);
        break;
    case 0x1a:
        if (bridge_a4(req,1,buf)!=2 || buf[0]) return false;
        s->known=true; s->state=buf[1];
        code(s,op,s->state);
        break;
    case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
        if (bridge_a4(req,1,buf)!=1 || buf[0]) return false;
        s->known=true;
        s->state=op==0x1c ? 2 : (op==0x1d || op==0x1e) ? 0:1;
        s->prepared=false;
        reply(s,op,NULL,0,false);
        break;
    default: return false;
    }
    return true;
}

int a4_input(A4 *s,A4Input *in,const uint8_t *p,size_t n,int64_t now)
{
    if (in->len && now-in->time_us>1500000) in->len=0;
    if (!n || n>sizeof in->data-in->len) { in->len=0; return -1; }
    memcpy(in->data+in->len,p,n);
    size_t total=in->len+n;
    in->len=0;
    if (memcmp(in->data,"\xff\x55\xaa",total<3 ? total:3)) return -1;
    if (total>=5) {
        size_t expected=5u+in->data[3];
        if (expected>sizeof in->data) return -1;
        if (total>=expected || (total==6 && !memcmp(in->data+3,"\x02\x00\x08",3)))
            return a4_write(s,in->data,total) ? 1:-1;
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
    reply(s,5,line,(size_t)k,false);
    return true;
}

static void list_next(A4 *s)
{
    size_t n=fetch(s,true,s->cursor,0);
    if (n==15 && s->block[0]==1) {
        s->listing=false;
        reply(s,0x2f,NULL,0,false);
        return;
    }
    if (n<=15 || n>43 || s->block[0]) goto failed;
    memcpy(s->cursor,s->block+15,n-15);
    s->cursor[n-15]=0;
    n=fetch(s,false,s->cursor,0);
    if (n<75 || s->block[0]) goto failed;
    if (!file_line(s,s->cursor,get32(s->block+7),get32(s->block+63)/16000)) goto failed;
    return;
failed:
    s->listing=false;
    code(s,5,1);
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
            reply(s,9,NULL,0,false);
        }
        return;
    }
    size_t n=fetch(s,false,s->file,s->offset);
    if (n<=15 || s->block[0] || get32(s->block+7)!=s->total || n-15>s->total-s->offset) {
        if (s->wifi) {
            const char failure[]="sendfile failure!";
            memcpy(s->bytes,failure,sizeof failure-1);
            s->used=sizeof failure-1;
            s->ending=true;
            return;
        }
        cancel(s);
        code(s,7,1);
        return;
    }
    memcpy(s->bytes,s->block+15,n-15);
    s->sent=0; s->used=n-15;
    s->offset+=(uint32_t)(n-15);
}

void a4_poll(A4 *s)
{
    if (s->used || s->listing || s->sending) return;
    uint8_t op=0x30,buf[VALUE_MAX];
    size_t n=bridge_a4(&op,1,buf);
    if (n<3 || buf[0]) return;
    if (buf[1]==0x30) reply(s,0x30,NULL,0,false);
    else if (s->known && s->state && !buf[2] && n>=35 && n<=39) {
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
        else reply(s,buf[2]==2 ? 0x1c : s->state==2 ? 0x1f:0x1b,NULL,0,false);
    }
    s->state=buf[2]; s->known=true;
}
