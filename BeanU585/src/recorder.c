#include "recorder.h"
#include "ff.h"
#include "ima.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FOLDER "0:/BEAN"
#define PREFIX FOLDER "/"
static FATFS volume;
static FIL file;
static Ima ima;
static unsigned seconds, ticks, clip_id, sound_db, samples, bytes;
static char filename[48], temp_path[64], read_name[48];
static bool gate_active, auto_recording;
bool recording_paused;
static unsigned remote_ticks, confirm_ticks;
static bool key_request, saved;

static bool finish(void);

// SW1 also starts the regulator. Require a stable release after boot.
// Decide on release so a shutdown press cannot first start another file.
bool recorder_key(bool pressed)
{
    static unsigned down, up;
    static bool armed;
    if (remote_ticks) --remote_ticks;
    if (confirm_ticks && !--confirm_ticks) key_request=false;
    if (pressed) {
        up=0;
        if (armed && down<250) ++down;
        return false;
    }
    if (down<3) down=0;
    if (up>=3 || ++up<3) return false;
    armed=true;
    unsigned held=down;
    down=0;
    if (held>=250) return finish();
    if (held>=100 && remote_ticks && !recording) {
        key_request=true;
        confirm_ticks=250;
    } else if (held>=3) record_toggle=1;
    return false;
}
unsigned threshold_db=75;
volatile unsigned sd_mounted, sd_error, recording, record_toggle, recorded_samples;

static bool check(FRESULT r)
{
    if (r==FR_OK) return true;
    sd_error=(unsigned)r;
    sd_mounted=recording=0;
    recording_paused=false;
    read_name[0]=0;
    return false;
}

bool recorder_mount(void)
{
    if (recording) return false;
    if (read_name[0]) f_close(&file);
    read_name[0]=0;
    sd_mounted=sd_error=0;
    if (!check(f_mount(&volume,"0:",1))) return false;
    FRESULT r=f_mkdir(FOLDER);
    if (r!=FR_EXIST && !check(r)) return false;
    DIR dir;
    if (!check(f_opendir(&dir,FOLDER))) return false;
    sd_mounted=check(f_closedir(&dir));
    return sd_mounted!=0;
}

static bool write_all(const void *data, unsigned size)
{
    UINT written=0;
    if (!check(f_write(&file,data,size,&written))) return false;
    if (written==size) return true;
    f_close(&file);
    return check(FR_DENIED); // includes full volume
}

static bool checkpoint(void)
{
    uint8_t header[IMA_HEADER];
    ima_header(header,samples-ima.used,bytes);
    return check(f_lseek(&file,0)) && write_all(header,sizeof header)
        && check(f_lseek(&file,IMA_HEADER+bytes)) && check(f_sync(&file));
}

static bool begin(bool automatic)
{
    if (recording) {
        // REC_ON takes over the current file without dropping audio.
        if (!automatic) auto_recording=recording_paused=false;
        return true;
    }
    if (!sd_mounted) return false;
    saved=false;
    if (read_name[0] && !check(f_close(&file))) return false;
    read_name[0]=0;
    // Reserve a new name even after reset without a clock. Never truncate an
    // existing recording. Only closed, finalised files appear in BLE listings.
    char path[64];
    for (;;) {
        snprintf(filename,sizeof filename,"%010u-tf-%06u.wav",seconds,++clip_id);
        snprintf(path,sizeof path,PREFIX "%s",filename);
        FRESULT r=f_stat(path,NULL);
        if (r==FR_OK) continue;
        if (r!=FR_NO_FILE) return check(r);
        strcpy(temp_path,path);
        strcpy(temp_path+strlen(path)-3,"tmp");
        r=f_open(&file,temp_path,FA_CREATE_NEW|FA_WRITE);
        if (r==FR_EXIST) continue;
        if (!check(r)) return false;
        break;
    }
    memset(&ima,0,sizeof ima);
    sd_error=0;
    recorded_samples=samples=bytes=0;
    uint8_t header[IMA_HEADER];
    ima_header(header,0,0);
    if (!write_all(header,sizeof header)) return false;
    auto_recording=automatic;
    confirm_ticks=0;
    key_request=false;
    recording_paused=false;
    recording=1;
    return true;
}

static bool flush_block(void)
{
    if (!write_all(ima.block,IMA_BLOCK)) return false;
    ima.used=0;
    bytes+=IMA_BLOCK;
    if (bytes%(128u*IMA_BLOCK)==0) return checkpoint();
    return true;
}

static bool finish(void)
{
    if (!recording) return true;
    recording_paused=false;
    if (!samples) {
        if (!check(f_close(&file)) || !check(f_unlink(temp_path))) return false;
        recording=0;
        return true;
    }
    if (ima.used) {
        // Hold last predictor for the padded tail. fact excludes padding.
        while (ima.used<IMA_SAMPLES) ima_push(&ima,ima.prediction);
        if (!flush_block()) return false;
    }
    if (!checkpoint() || !check(f_close(&file))) return false;
    char path[64];
    snprintf(path,sizeof path,PREFIX "%s",filename);
    if (!check(f_rename(temp_path,path))) return false;
    saved=true;
    recording=0;
    return true;
}

void recorder_frame(const int32_t *words, float level, bool active)
{
    // Trigger only once per detector session. A manual stop, card error or
    // recording limit must not reopen a file on the very next audio frame.
    bool rising=active && !gate_active;
    gate_active=active;
    sound_db=level>0 ? (unsigned)(level+0.5f) : 0;
    if (++ticks==50) { ++seconds; ticks=0; }
    if (record_toggle) {
        record_toggle=0;
        if (recording) finish();
        else begin(false);
    } else if (rising && !recording) begin(true);
    if (!recording || recording_paused) return;
    // Preserve the original 48->16 kHz averaging and unity recording gain.
    for (unsigned i=0;i<960;i+=3) {
        int sum=(words[i]>>8)+(words[i+1]>>8)+(words[i+2]>>8);
        ima_push(&ima,sum/(3*256));
        ++samples;
        if (ima.used==IMA_SAMPLES && !flush_block()) return;
    }
    recorded_samples=samples;
    // Include the last 20 ms so a 250-frame timeout saves exactly 5 s.
    if ((auto_recording && !active) || samples>=IMA_RATE*3600u) finish();
}

void recorder_overrun(void)
{
    if (recording) {
        finish();
        if (!sd_error) sd_error=100; // incomplete session, never hide gaps
    }
}

static bool control(const uint8_t *data, size_t n)
{
    if (!valid_command(data,n)) return false;
    char cmd[16];
    memcpy(cmd,data,n);
    cmd[n]=0;
    if (!strcmp(cmd,"REC_ON")) return begin(false);
    if (!strcmp(cmd,"REC_OFF")) return finish();
    if (!strncmp(cmd,"TIME:",5)) {
        seconds=(unsigned)strtoul(cmd+5,NULL,10);
        ticks=0;
    } else if (!strncmp(cmd,"VAD_DB:",7)) {
        threshold_db=(unsigned)strtoul(cmd+7,NULL,10);
    } else return false;
    return true;
}

static size_t status_json(uint8_t *out)
{
    int n=snprintf((char *)out,VALUE_MAX,
        "{\"record\":\"%s\",\"sdcard\":\"%s\",\"storage\":\"eMMC\",\"sd_error\":%u,"
        "\"wifi_state\":\"OFF\",\"sound_db\":%u,\"vad_db\":%u,\"gate\":%u,"
        "\"record_seg\":%u,\"record_sec\":%u,\"record_bytes\":%u,\"record_file\":\"%s\"}",
        recording ? (recording_paused ? "PAUSED":"ON"):"OFF",sd_mounted ? "MOUNTED":"NONE",sd_error,
        sound_db,threshold_db,gate_active ? 1u:0u,recording ? 1u:0u,
        recording ? samples/IMA_RATE:0u,recording ? bytes+IMA_HEADER:0u,
        recording ? filename:"");
    return n>0 && n<VALUE_MAX ? (size_t)n:0;
}

// Only publish names generated by this firmware, never accept arbitrary paths.
static bool own_name(const char *s)
{
    size_t n=strlen(s);
    if (n<24 || n>28 || strncmp(s+10,"-tf-",4) || strcmp(s+n-4,".wav")) return false;
    for (size_t i=0;i<n-4;i++)
        if ((i<10 || i>=14) && (s[i]<'0' || s[i]>'9')) return false;
    return true;
}

static bool next_file(const char *after, char *best, unsigned *total)
{
    DIR dir;
    FILINFO item;
    if (!check(f_opendir(&dir,FOLDER))) return false;
    best[0]=0;
    for (;;) {
        FRESULT r=f_readdir(&dir,&item);
        if (r!=FR_OK) { f_closedir(&dir); return check(r); }
        if (!item.fname[0]) break;
        if ((item.fattrib & AM_DIR) || !own_name(item.fname) || item.fsize<IMA_HEADER ||
            strcmp(item.fname,after)<=0 || (best[0] && strcmp(item.fname,best)>=0)) continue;
        strcpy(best,item.fname);
        *total=(unsigned)item.fsize;
    }
    return check(f_closedir(&dir));
}

static size_t file_request(const uint8_t *req, size_t len, uint8_t *out)
{
    if (!valid_request(req,len)) return 0;
    out[1]=req[1]; out[2]=req[2];
    out[0]=recording ? 2:5;
    if (recording || !sd_mounted) return 3;
    char name[81];
    memcpy(name,req+7,len-7);
    name[len-7]=0;
    unsigned offset=get32(req+3), total=0;
    UINT n=0;
    if (req[0]==1) {
        char best[48];
        if (!next_file(name,best,&total)) return 3;
        n=(UINT)strlen(best);
        memcpy(out+15,best,n);
        out[0]=n ? 0:1;
    } else {
        if (!own_name(name)) return 3;
        if (strcmp(name,read_name)) {
            if (read_name[0] && !check(f_close(&file))) return 3;
            read_name[0]=0;
            char path[64];
            strcpy(path,PREFIX);
            strcat(path,name);
            FRESULT r=f_open(&file,path,FA_READ);
            if (r==FR_NO_FILE || !check(r)) return 3;
            strcpy(read_name,name);
        }
        total=(unsigned)f_size(&file);
        if (offset>=total || !check(f_lseek(&file,offset)) ||
            !check(f_read(&file,out+15,480,&n)) || !n) return 3;
        out[0]=0;
    }
    put32(out+3,offset);
    put32(out+7,total);
    put32(out+11,bean_crc(out+15,n));
    return 15+n;
}

// Private SPI operations. The C3 handles BLE framing and virtual root paths.
// Every response begins with an explicit status, never acknowledge failed I/O.
static size_t a4_request(const uint8_t *p, size_t n, uint8_t *out)
{
    out[0]=1;
    if (!n || n>REQUEST_MAX) return 1;
    if (p[0]==0x30 && n==2 && p[1]<=1 && confirm_ticks && !key_request) {
        confirm_ticks=0;
        out[0]=(!p[1] || begin(false)) ? 0:1;
        return 1;
    }
    if (p[0]==0x12) {
        if (!sd_mounted || recording || n<2 || n>29 || memchr(p+1,0,n-1)) return 1;
        char name[29],path[64];
        memcpy(name,p+1,n-1);
        name[n-1]=0;
        if (!own_name(name)) return 1;
        snprintf(path,sizeof path,PREFIX "%s",name);
        FILINFO info;
        if (f_stat(path,&info)!=FR_OK || (info.fattrib & (AM_DIR|AM_RDO))) return 1;
        if (!strcmp(name,read_name)) {
            if (!check(f_close(&file))) return 1;
            read_name[0]=0;
        }
        out[0]=f_unlink(path)==FR_OK ? 0:1;
        return 1;
    }
    if (p[0]==0x13 && n==5) {
        seconds=get32(p+1);
        ticks=0;
        out[0]=0;
        return 1;
    }
    if (n!=1) return 1;
    switch (p[0]) {
    case 0x30: // C3 requests local key events when A4 is active
        remote_ticks=75;
        out[0]=0;
        out[1]=key_request ? 0x30:0;
        key_request=false;
        out[2]=!recording ? 0 : recording_paused ? 2:1;
        if (!recording && saved) {
            put32(out+3,IMA_HEADER+bytes);
            put32(out+7,samples/IMA_RATE);
            size_t len=strlen(filename);
            memcpy(out+11,filename,len);
            return 11+len;
        }
        return 3;
    case 0x1a:
        out[0]=0;
        out[1]=!recording ? 0 : recording_paused ? 2:1;
        return 2;
    case 0x1b:
        if (!begin(false)) return 1;
        break;
    case 0x1c:
        if (!recording) return 1;
        auto_recording=false;
        recording_paused=true;
        break;
    case 0x1d:
        if (!recording || !finish()) return 1;
        break;
    case 0x1e:
        if (!recording || !check(f_close(&file)) || !check(f_unlink(temp_path))) return 1;
        recording=0;
        recording_paused=false;
        break;
    case 0x1f:
        if (!recording || !recording_paused) return 1;
        recording_paused=false;
        break;
    case 0x2e: {
        FATFS *fs;
        DWORD free_clusters;
        if (!sd_mounted || recording || f_getfree("0:",&free_clusters,&fs)!=FR_OK) return 1;
        // KiB, rounded down after multiplication (512-byte sectors).
        put32(out+1,(uint32_t)((uint64_t)(fs->n_fatent-2)*fs->csize/2));
        put32(out+5,(uint32_t)((uint64_t)free_clusters*fs->csize/2));
        out[0]=0;
        return 9;
    }
    default: return 1;
    }
    out[0]=0;
    return 1;
}

size_t recorder_request(uint8_t op, const uint8_t *data, size_t n, uint8_t *out)
{
    if (op==BEAN_A4) return a4_request(data,n,out);
    if (op==BEAN_STATUS && n==0) return status_json(out);
    if (op==BEAN_CONTROL) { out[0]=control(data,n) ? 0:1; return 1; }
    if (op==BEAN_FILE) return file_request(data,n,out);
    return 0;
}
