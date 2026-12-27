#include "a4.h"
#include "bridge.h"
#include <string.h>

// E0 is an opt-in local extension. All callbacks run on the authenticated
// NimBLE host thread. Never wait for a phone, socket or a full file here.
enum { STOPPED=0, ARMED=1, READY=2, RECONNECT=3, COMPLETE=4,
       ADMISSION=5, NETWORK=6, SOURCE=7, CHECKSUM=8, UNPLUGGED=9 };
enum { SECOND=1000000, HEADER=44, ACK=12 };

static void event(A4 *s,unsigned reason)
{
    uint8_t data[5]={(uint8_t)reason};
    put32(data+1,s->sync.seq);
    a4_reply(s,0xe0,data,sizeof data,false);
}

static unsigned stop(A4 *s,unsigned reason)
{
    if (!a4_ap(false)) reason=NETWORK;
    event(s,reason);
    s->sync=(A4Sync){0};
    return 250;
}

bool a4_sync_command(A4 *s,uint8_t mode)
{
    if (s->sync_preempted || mode>2 || s->used || s->listing || s->sending) return false;
    if (!mode) { stop(s,STOPPED); return true; }
    if (s->sync.phase>SYNC_ARMED || !a4_ap(false)) return false;
    // A completed 07 without 08 is only a reservation. E0 takes ownership
    // after the 2D reply has drained, never during an actual transfer.
    s->prepared=false;
    s->file[0]=0;
    s->offset=s->total=0;
    s->sync=(A4Sync){.phase=SYNC_ARMED,.automatic=mode==1};
    event(s,ARMED);
    return true;
}

static bool next_file(A4 *s)
{
    A4Sync *x=&s->sync;
    uint8_t req[]={5,x->seq==0};
    size_t n=bridge_a4(req,sizeof req,s->block);
    if (n==1 && s->block[0]==1) {
        s->file[0]=0;
        return true;
    }
    if (n<33 || n>37 || s->block[0]) return false;
    memcpy(s->file,s->block+9,n-9);
    s->file[n-9]=0;
    s->total=get32(s->block+1);
    return s->total>0;
}

static void header(A4 *s)
{
    A4Sync *x=&s->sync;
    x->sent=x->crc=s->offset=0;
    memset(x->io,0,HEADER);
    memcpy(x->io,"A4S1",4);
    put32(x->io+4,x->seq+1);
    put32(x->io+8,s->total);
    memcpy(x->io+12,s->file,strlen(s->file));
    x->phase=SYNC_HEADER;
    x->used=HEADER;
}

static unsigned retry(A4 *s,int64_t now,unsigned reason)
{
    A4Sync *x=&s->sync;
    a4_stop_tcp();
    if (++x->retries>3) return stop(s,reason);
    x->phase=SYNC_CONNECT;
    x->deadline=now+15*SECOND;
    event(s,RECONNECT);
    return 100;
}

unsigned a4_sync_tick(A4 *s,int64_t now)
{
    A4Sync *x=&s->sync;
    // Defer the cancellation notification until the 1B reply has drained.
    if (s->sync_preempted && !s->used) {
        s->sync_preempted=false;
        return stop(s,ADMISSION);
    }
    if (x->phase==SYNC_OFF || s->used || s->listing || s->sending ||
        s->prepared || s->disconnect) return 0;
    if (now>=x->next_check) {
        uint8_t op=0xe0;
        if (bridge_a4(&op,1,s->block)!=7 || s->block[0]) return stop(s,ADMISSION);
        bool dock=s->block[1]!=0;
        unsigned blocked=s->block[2];
        uint32_t generation=get32(s->block+3);
        x->next_check=now+SECOND/4;
        if (x->phase==SYNC_ARMED) {
            // While waiting, leave the AP off and let the cell recover.
            if (x->automatic && (!dock || blocked==1 || blocked==2)) return 250;
            if (blocked) return stop(s,ADMISSION);
            x->dock_seq=generation;
            if (!next_file(s)) return stop(s,SOURCE);
            if (!s->file[0]) return stop(s,COMPLETE);
            uint8_t info[3+SYNC_KEY_LEN]={READY};
            unsigned port=a4_session_ap(info+3);
            if (!port) return stop(s,NETWORK);
            info[1]=(uint8_t)port;
            info[2]=(uint8_t)(port>>8);
            a4_reply(s,0xe0,info,sizeof info,false);
            x->phase=SYNC_CONNECT;
            x->deadline=now+45*SECOND;
            return 100;
        }
        if (x->automatic && (!dock || generation!=x->dock_seq)) return stop(s,UNPLUGGED);
        if (blocked) return stop(s,ADMISSION);
    }
    if (x->phase==SYNC_ARMED) return 250;
    if (x->phase==SYNC_CONNECT) {
        if (now>=x->deadline) return stop(s,NETWORK);
        if (!a4_tcp_ready()) return 100;
        header(s);
    }
    if (x->phase==SYNC_FINAL) {
        if (now>=x->deadline) return stop(s,NETWORK);
        int got=a4_recv_tcp(x->io+x->used,8-x->used);
        if (got<0) return stop(s,NETWORK);
        x->used+=(size_t)got;
        if (x->used<8) return 20;
        return stop(s,memcmp(x->io,"END1",4) || get32(x->io+4)!=x->seq ? NETWORK:COMPLETE);
    }
    if (x->phase==SYNC_ACK) {
        if (now>=x->deadline) return retry(s,now,NETWORK);
        int n=a4_recv_tcp(x->io+x->used,ACK-x->used);
        if (n<0) return retry(s,now,NETWORK);
        x->used+=(size_t)n;
        if (x->used<ACK) return 20;
        if (memcmp(x->io,"ACK1",4) || get32(x->io+4)!=x->seq+1 ||
            get32(x->io+8)!=x->crc) return retry(s,now,CHECKSUM);
        ++x->seq;
        x->retries=0;
        if (!next_file(s)) return stop(s,SOURCE);
        if (s->file[0]) header(s);
        else {
            x->phase=SYNC_DONE;
            memcpy(x->io,"END1",4);
            put32(x->io+4,x->seq);
            x->used=8;
            x->sent=0;
        }
    }
    if (x->phase==SYNC_DATA && !x->used) {
        if (s->offset==s->total) {
            put32(x->io,x->crc);
            x->used=4;
            x->phase=SYNC_CRC;
        } else {
            size_t n=a4_fetch(s,s->file,s->offset);
            if (!n || get32(s->block+7)!=s->total) return stop(s,SOURCE);
            x->used=n-15;
            memcpy(x->io,s->block+15,x->used);
            x->crc=bean_crc_update(x->crc,x->io,x->used);
            s->offset+=(uint32_t)x->used;
        }
    }
    int n=a4_send_tcp(x->io+x->sent,x->used-x->sent);
    if (n<0) return x->phase==SYNC_DONE ? stop(s,NETWORK):retry(s,now,NETWORK);
    x->sent+=(size_t)n;
    if (x->sent<x->used) return n ? 1:10;
    x->used=x->sent=0;
    if (x->phase==SYNC_DONE) {
        x->phase=SYNC_FINAL;
        x->deadline=now+10*SECOND;
    }
    if (x->phase==SYNC_HEADER) x->phase=SYNC_DATA;
    if (x->phase==SYNC_CRC) {
        x->phase=SYNC_ACK;
        x->deadline=now+10*SECOND;
    }
    return 1;
}
