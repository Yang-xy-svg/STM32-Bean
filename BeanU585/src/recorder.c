#include "recorder.h"
#include "detector.h"
#include "power.h"
#include "ff.h"
#ifdef _MSC_VER
// FatFs supplies Windows macros that conflict with UCRT math.h.
#undef isinf
#undef isnan
#endif
#include "dialogue.h"
#include "diskio.h"
#include "ima.h"
#include "decimate.h"
#include "pairing.h"
#include "rtc_stamp.h"
#ifndef BEAN_TEST_DISK
#include "r53.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FOLDER "0:/BEAN"
#define PREFIX FOLDER "/"
static FATFS volume;
static FIL file;
static Ima ima;
static Decimator decimator;
_Static_assert(IMA_RATE==16000 && SAMPLES==3*DIALOGUE_FRAME && FRAME_MS==20,
               "Review dialogue filter and timing for new sample rate");
static Dialogue dialogue;
static float file_pcm[DIALOGUE_FRAME];
static PairDisplay display;

bool recorder_pair_light(uint32_t frame,bool normal)
{
    return pair_led(&display,frame,normal);
}

unsigned recorder_green_duty(uint32_t frame,bool steady)
{
    static uint32_t start;
    static bool breathing;
    // Pairing (including dark gaps) overrides charging, which in turn
    // overrides the steady power light. Fault shutdown never leaves PWM on.
    if (power_should_stop()) {
        breathing=false;
        return 0;
    }
    bool on=recorder_pair_light(frame,steady);
    if (display.active || bean_power.charge!=1) {
        breathing=false;
        return on ? GREEN_PWM_TICKS : 0;
    }
    if (!breathing) {
        start=frame;
        breathing=true;
    }
    // 128 x 20 ms. Square the triangle for a softer fade at low levels.
    // Stay inside (0, GREEN_PWM_TICKS) so PWM runs through both extrema.
    unsigned phase=(frame-start)%128u;
    unsigned level=phase<=64u ? phase : 128u-phase;
    return 4u+level*level*15u/16u;
}

void recorder_pair_clear(void)
{
    display=(PairDisplay){0};
}

static BeanClock rtc;
static unsigned clip_id, sound_db, samples, bytes;
static char filename[48], temp_path[64], read_name[48];
static bool gate_active, auto_recording;
static bool voice_pending;
volatile unsigned voice_discarded;
enum { SYNC_BYTES=128u*IMA_BLOCK };
// A provisional .tmp must never be recovered as a published RIFF file.
#define PENDING_TAG "BVA1"
// Keep an automatic file open through press and release debounce. Its
// five-second deadline can fall anywhere inside that gesture.
static bool key_holds_auto;
bool recording_paused;
static unsigned remote_ticks, confirm_ticks;
static bool key_request, saved, paste_mode;
static DIR list_dir;
static bool list_open;
// A reset of U3, a cancelled list or an unplugged dock need not produce
// another "next entry" call. Bound the lifetime of an abandoned cursor.
// A live E0 transfer renews this on each read, including long recordings.
enum { LIST_IDLE_FRAMES=180u*50u };
static unsigned list_idle;

/* Only local changes are queued. Commands issued by the peer are replied to
 * directly. Carry the actual filename even if a new recording has begun. */
typedef struct {
    uint8_t op, value;
    uint32_t size, duration;
    char name[32];
} LocalEvent;
enum { EVENT_SLOTS=8 };
static LocalEvent events[EVENT_SLOTS];
static unsigned event_head,event_count;
volatile unsigned event_overflow;
static unsigned double_wait;

static void local_event(uint8_t op,uint8_t value)
{
    if (!remote_ticks) return;
    if (event_count==EVENT_SLOTS) {
        ++event_overflow;
        event_head=(event_head+1)%EVENT_SLOTS;
        --event_count;
    }
    LocalEvent *ev=&events[(event_head+event_count++)%EVENT_SLOTS];
    ev->op=op;
    ev->value=value;
    if (op==0x1d) {
        ev->size=IMA_HEADER+bytes;
        ev->duration=samples/IMA_RATE;
        memcpy(ev->name,filename,strlen(filename)+1);
    }
}

static void end_listing(void)
{
    if (list_open) f_closedir(&list_dir);
    list_open=false;
}

static bool finish(void);
static bool accept_audio(void);
static bool own_name(const char *name);
enum { SEGMENT_SAMPLES=3600u*IMA_RATE };
volatile uint32_t storage_request, storage_sector, storage_sectors;
volatile unsigned storage_scan, storage_result;
volatile unsigned storage_retries, storage_recovered, storage_skipped;
volatile unsigned storage_last_error, recording_segments;
static uint32_t next_mount;
static unsigned backoff;
static bool retry_needed;


// SW1 also starts the regulator. Require a stable release after boot.
// Decide on release so a shutdown press cannot first start another file.
bool recorder_key(bool pressed)
{
    static unsigned down, up;
    static bool armed, held_paste, held_auto, expired;
    if (remote_ticks && !--remote_ticks) {
        if (down && held_paste) expired=true;
        paste_mode=false;
        double_wait=event_head=event_count=0;
        key_request=false;
        confirm_ticks=0;
    }
    if (double_wait) --double_wait;
    if (confirm_ticks && !--confirm_ticks) key_request=false;
    if (pressed) {
        up=0;
        if (armed && down<250) {
            if (!down) {
                held_paste=paste_mode;
                held_auto=recording && auto_recording;
                key_holds_auto=!held_paste;
                expired=false;
            }
            ++down;
            if (down==40 && held_paste && paste_mode && !expired) local_event(0x45,1);
        }
        return false;
    }
    if (down<3) {
        down=0;
        key_holds_auto=false;
    }
    if (up>=3 || ++up<3) return false;
    armed=true;
    unsigned held=down;
    down=0;
    key_holds_auto=false;
    if (held>=250) return recorder_shutdown();
    // A lost link must never convert a paste gesture into a recording.
    if (!held || expired || held_paste!=paste_mode) return false;
    if (held_paste) {
        if (held>=40) { local_event(0x45,2); double_wait=0; }
        else if (held>=3 && double_wait) { local_event(0x45,3); double_wait=0; }
        else if (held>=3) double_wait=20;
        return false;
    }
    if (held<100 && (held_auto || (recording && auto_recording))) {
        // Short press takes ownership in place, even if the click itself
        // triggered the gate. Do not toggle if the App stopped it meanwhile.
        if (recording && auto_recording && power_can_write() && accept_audio())
            auto_recording=false;
        return false;
    }
    if (held>=100 && remote_ticks && !recording) {
        key_request=true;
        confirm_ticks=250;
    } else if (held>=3) record_toggle=1;
    return false;
}
enum { DEFAULT_DB=75, DEFAULT_WINDOW=5 };
unsigned threshold_db=DEFAULT_DB;
unsigned voice_window_seconds=DEFAULT_WINDOW;
static uint32_t vad_sequence;
volatile unsigned sd_mounted, sd_error, recording, record_toggle, recorded_samples;

static bool check(FRESULT r)
{
    if (r==FR_OK) return true;
    sd_error=storage_last_error=(unsigned)r;
    // FR_DENIED includes a full directory. Keep existing audio readable
    // so the owner can export and free space without a power cycle.
    if (r!=FR_DENIED && r!=FR_WRITE_PROTECTED && r!=FR_EXIST) sd_mounted=0;
    recording=0;
    list_open=false;
    recording_paused=false;
    read_name[0]=0;
    retry_needed=(r==FR_DISK_ERR || r==FR_NOT_READY || r==FR_TIMEOUT ||
                  r==FR_INVALID_OBJECT || r==FR_INT_ERR);
    return false;
}

// Only touch the inactive slot. BVS1 | sequence | dB | seconds | 00 00 | CRC32.
// FAT32/exFAT volumes also hold audio, so keep settings outside WAV/TMP scans.
static const char *vad_path(unsigned slot)
{
    return slot ? PREFIX "VAD1.BIN" : PREFIX "VAD0.BIN";
}

static FRESULT restore_vad(void)
{
    unsigned db=DEFAULT_DB,seconds=DEFAULT_WINDOW;
    uint32_t latest=0;
    bool found=false;
    for (unsigned slot=0;slot<2;slot++) {
        FIL f;
        FRESULT r=f_open(&f,vad_path(slot),FA_READ);
        if (r==FR_NO_FILE) continue;
        if (r!=FR_OK) return r;
        uint8_t b[16];
        UINT got=0;
        if (f_size(&f)==sizeof b) r=f_read(&f,b,sizeof b,&got);
        FRESULT closed=f_close(&f);
        if (r!=FR_OK) return r;
        if (closed!=FR_OK) return closed;
        if (got!=sizeof b || memcmp(b,"BVS1",4) || (get32(b+4)&1u)!=slot ||
            !valid_vad(b[8],b[9]) || bean_crc(b,12)!=get32(b+12)) continue;
        uint32_t seq=get32(b+4);
        if (!found || (int32_t)(seq-latest)>0) {
            latest=seq;
            db=b[8];
            seconds=b[9];
            found=true;
        }
    }
    vad_sequence=latest;
    threshold_db=db;
    voice_window_seconds=seconds;
    return FR_OK;
}

static FRESULT write_vad(uint32_t seq,unsigned db,unsigned seconds)
{
    uint8_t b[16]={'B','V','S','1'};
    put32(b+4,seq);
    b[8]=(uint8_t)db;
    b[9]=(uint8_t)seconds;
    uint32_t crc=bean_crc(b,12);
    // Stage an invalid record. A failed first sync cannot promote it.
    put32(b+12,~crc);
    FIL f;
    FRESULT r=f_open(&f,vad_path(seq&1u),FA_OPEN_ALWAYS|FA_READ|FA_WRITE);
    if (r!=FR_OK) return r;
    UINT n=0;
    if (f_size(&f)) {
        uint8_t magic[4];
        r=f_read(&f,magic,sizeof magic,&n);
        if (r==FR_OK && (n!=sizeof magic || memcmp(magic,b,4) || f_size(&f)>sizeof b))
            r=FR_EXIST; // never replace unrelated content
        if (r==FR_OK) r=f_lseek(&f,0);
    }
    if (r==FR_OK) r=f_write(&f,b,sizeof b,&n);
    if (r==FR_OK && n!=sizeof b) r=FR_DENIED;
    if (r==FR_OK) r=f_sync(&f);
    if (r==FR_OK) r=f_lseek(&f,12);
    put32(b+12,crc);
    if (r==FR_OK) r=f_write(&f,b+12,4,&n);
    if (r==FR_OK && n!=4) r=FR_DENIED;
    // FatFs f_close synchronizes the final CRC before returning success.
    FRESULT closed=f_close(&f);
    return r==FR_OK ? closed:r;
}

static bool set_vad(unsigned db,unsigned seconds)
{
    if (!valid_vad(db,seconds) || recording || recording_paused ||
        !sd_mounted || storage_scan || !power_can_write()) return false;
    if (db==threshold_db && seconds==voice_window_seconds) return true;
    if (!check(write_vad(vad_sequence+1u,db,seconds))) return false;
    ++vad_sequence;
    threshold_db=db;
    voice_window_seconds=seconds;
    return true;
}

/* Recover only names and RIFF format written by this firmware. Never replace a
 * published recording, and never infer audio beyond FatFs's durable file size.
 * Require an intact ADPCM format and plausible first/last complete blocks.
 * An interrupted header update may leave old lengths, including zero. */
static FRESULT recover_one(const char *name, FSIZE_t length)
{
    char src[64], dst[64], wav[32];
    size_t len=strlen(name);
    if (len<24 || len>28 || strcmp(name+len-4,".tmp")) return FR_OK;
    memcpy(wav,name,len+1);
    memcpy(wav+len-3,"wav",3);
    if (!own_name(wav)) return FR_OK;
    snprintf(src,sizeof src,PREFIX "%s",name);
    snprintf(dst,sizeof dst,PREFIX "%s",wav);
    FRESULT r=f_stat(dst,NULL);
    if (r!=FR_OK && r!=FR_NO_FILE) return r;
    if (r==FR_OK || length<IMA_HEADER+IMA_BLOCK ||
        length>IMA_HEADER+((SEGMENT_SAMPLES+IMA_SAMPLES-1)/IMA_SAMPLES)*IMA_BLOCK) {
        ++storage_skipped;
        return FR_OK;
    }
    r=f_open(&file,src,FA_READ|FA_WRITE);
    if (r!=FR_OK) return r;
    uint8_t h[IMA_HEADER], expect[IMA_HEADER], block[4];
    UINT got=0, written=0;
    unsigned blocks=(unsigned)(length-IMA_HEADER)/IMA_BLOCK;
    unsigned valid=blocks*IMA_BLOCK;
    bool ok=false;
    ima_header(expect,0,0);
    r=f_read(&file,h,sizeof h,&got);
    if (r!=FR_OK || got!=sizeof h) goto close_file;
    // A reset between close and unlink can leave a rejected candidate.
    // Only remove our exact provisional header under an owned, unpaired
    // temporary name. Never interpret arbitrary damaged RIFF as a rejection.
    if (!memcmp(h,PENDING_TAG,4) && !memcmp(h+4,expect+4,sizeof h-4) &&
        (length-IMA_HEADER)%IMA_BLOCK==0) {
        r=f_close(&file);
        return r==FR_OK ? f_unlink(src):r;
    }
    if (memcmp(h,expect,4) || memcmp(h+8,expect+8,40) ||
        memcmp(h+52,"data",4)) goto close_file;
    for (unsigned i=0;i<2;i++) {
        r=f_lseek(&file,IMA_HEADER+(i ? valid-IMA_BLOCK:0));
        if (r!=FR_OK) goto close_file;
        r=f_read(&file,block,sizeof block,&got);
        if (r!=FR_OK || got!=sizeof block || block[2]>88 || block[3]) goto close_file;
    }
    unsigned fact=get32(h+48);
    if (get32(h+56)!=valid || fact<=(blocks-1)*IMA_SAMPLES || fact>blocks*IMA_SAMPLES)
        fact=blocks*IMA_SAMPLES;
    if (fact>SEGMENT_SAMPLES) fact=SEGMENT_SAMPLES;
    ima_header(expect,fact,valid);
    if (length>IMA_HEADER+valid) {
        r=f_lseek(&file,IMA_HEADER+valid);
        if (r==FR_OK) r=f_truncate(&file);
        if (r!=FR_OK) goto close_file;
    }
    if (memcmp(expect,h,sizeof h)) {
        r=f_lseek(&file,0);
        if (r==FR_OK) r=f_write(&file,expect,sizeof expect,&written);
        if (r==FR_OK && written!=sizeof expect) r=FR_DENIED;
        if (r!=FR_OK) goto close_file;
    }
    r=f_sync(&file);
    ok=r==FR_OK;
close_file:
    {
        FRESULT close_result=f_close(&file);
        if (r!=FR_OK) return r;
        if (close_result!=FR_OK) return close_result;
    }
    if (!ok) { ++storage_skipped; return FR_OK; }
    r=f_rename(src,dst);
    if (r==FR_OK) ++storage_recovered;
    return r;
}

bool recorder_mount(void)
{
    // Mount may create the directory and repair interrupted files.
    if (recording || storage_scan || !power_can_write()) return false;
    end_listing();
    if (read_name[0]) f_close(&file);
    read_name[0]=0;
    sd_mounted=sd_error=0;
    retry_needed=false;
    if (!check(f_mount(&volume,"0:",1))) return false;
    FRESULT r=f_mkdir(FOLDER);
    if (r!=FR_EXIST && !check(r)) return false;
    DIR dir;
    FILINFO item;
    if (!check(f_opendir(&dir,FOLDER))) return false;
    storage_skipped=0;
    uint32_t latest=0;
    for (;;) {
        r=f_readdir(&dir,&item);
        if (r!=FR_OK || !item.fname[0]) break;
        if (item.fattrib & (AM_DIR|AM_RDO)) continue;
        if (item.fsize>=IMA_HEADER+IMA_BLOCK && own_name(item.fname)) {
            uint64_t stamp=0;
            for (unsigned i=0;i<10;++i) stamp=stamp*10u+(item.fname[i]-'0');
            if (stamp<=UINT32_MAX && stamp>latest) latest=(uint32_t)stamp;
        }
        r=recover_one(item.fname,item.fsize);
        if (r==FR_DENIED || r==FR_WRITE_PROTECTED || r==FR_EXIST) {
            storage_last_error=(unsigned)r;
            ++storage_skipped;
            continue;
        }
        if (r!=FR_OK) break;
    }
    FRESULT closed=f_closedir(&dir);
    if (!check(r) || !check(closed)) return false;
    if (!check(restore_vad())) return false;
    time_restore(&rtc);
    time_from_name(&rtc,latest);
    backoff=0;
    sd_mounted=1;
    return true;
}

/* One attempt after 2 s, doubling to a 32 s ceiling. No format on failure.
 * "frame" is the DMA producer count, including frames lost under load. */
void recorder_service(uint32_t frame)
{
    if (power_should_stop()) {
        recorder_shutdown();
        return;
    }
    if (!power_can_write()) return;
    if (recording || storage_scan) return;
    if (sd_mounted) {
        if (rtc.pending && !list_open && power_can_transfer() &&
            (!rtc.retry_at || (int32_t)(rtc.seconds-rtc.retry_at)>=0))
            time_store(&rtc);
        return;
    }
    if (!retry_needed) return;
    if (!backoff) { backoff=100; next_mount=frame+backoff; return; }
    if ((int32_t)(frame-next_mount)<0) return;
    ++storage_retries;
    if (!recorder_mount()) {
        if (backoff<1600) backoff*=2;
        next_mount=frame+backoff;
    }
}

/* Only for a verified NEW device, armed locally using SWD.
 * One sector per idle pass keeps audio/keys/watchdog live. Any foreign byte,
 * loss of input, cancellation or read failure aborts before the first write.
 * 1 scanning, 2 ready, 3 interlock, 4 nonblank, 5 disk error, 6 mkfs error. */
static bool provision_ready(bool external)
{
    if (storage_request!=STORAGE_INIT_BLANK || !power_can_transfer()) return false;
    // Require live VBUS to match the debounced source. Only battery-only
    // provisioning needs the extra margin above the normal transfer limit.
    if (external!=bean_power.docked) return false;
    if (!external && bean_power.latest_mv<=3700u) return false;
#ifndef BEAN_TEST_DISK
    // Recheck the physical interlock after the last blocking sector read.
    if ((!(GPIOC->IDR & VBUS_N))!=external) return false;
    if (external && !(GPIOB->IDR & (1u<<12))) return false;
#endif
    return true;
}

void recorder_provision_step(bool external)
{
    static BYTE erased;
    static bool started_external;
    if (!storage_scan && storage_request!=STORAGE_INIT_BLANK) return;
    if ((storage_scan && started_external!=external) ||
        !provision_ready(external) || recording ||
        sd_mounted || sd_error!=FR_NO_FILESYSTEM) {
        storage_result=3;
        goto done;
    }
    if (!storage_scan) {
        LBA_t count=0;
        if (disk_initialize(0) || disk_ioctl(0,GET_SECTOR_COUNT,&count)!=RES_OK ||
            count<65536u) { storage_result=5; goto done; }
        started_external=external;
        storage_sector=0;
        storage_sectors=count;
        storage_scan=storage_result=1;
    }
    BYTE work[2048];
    if (disk_read(0,work,storage_sector,1)!=RES_OK) { storage_result=5; goto done; }
    if (!storage_sector) erased=work[0];
    if (erased!=0 && erased!=0xff) { storage_result=4; goto done; }
    for (unsigned i=0;i<512;i++) {
        if (work[i]!=erased) { storage_result=4; goto done; }
    }
    if (++storage_sector<storage_sectors) return;
    /* FAT32, unpartitioned user area. 32 KiB clusters on the R5.3 4 GB part. */
    MKFS_PARM opts={FM_FAT32|FM_SFD,2,1,0,storage_sectors>=5000000u ? 32768u:512u};
    if (!provision_ready(external)) { storage_result=3; goto done; }
    FRESULT result=f_mkfs("0:",&opts,work,sizeof work);
    storage_scan=storage_request=0;
    if (!check(result)) { storage_result=6; return; }
    storage_result=recorder_mount() ? 2:5;
    return;
done:
    storage_scan=storage_request=0;
}

static bool write_all(const void *data, unsigned size)
{
    UINT written=0;
    if (!check(f_write(&file,data,size,&written))) return false;
    if (written==size) return true;
    if (!check(f_close(&file))) return false;
    /* A full disk is still readable. Keep list, read and delete operational.
     * An empty header created on a full disk must not consume a new long
     * filename on every retry. Preserve any file with a complete audio block. */
    if (!bytes && !check(f_unlink(temp_path))) return false;
    recording=0;
    recording_paused=false;
    sd_error=storage_last_error=FR_DENIED;
    return false;
}

static bool checkpoint(void)
{
    // bytes counts only complete, live blocks. Persist a padded COPY at
    // the tail, then rewind to let the live encoder overwrite it on resume.
    // 'fact' counts real samples only, including the first short frame.
    unsigned durable=bytes;
    if (ima.used) {
        Ima tail=ima;
        while (tail.used<IMA_SAMPLES) ima_push(&tail,tail.prediction);
        if (!write_all(tail.block,IMA_BLOCK)) return false;
        durable+=IMA_BLOCK;
    }
    uint8_t header[IMA_HEADER];
    ima_header(header,samples,durable);
    return check(f_lseek(&file,0)) && write_all(header,sizeof header)
        && check(f_lseek(&file,IMA_HEADER+bytes)) && check(f_sync(&file));
}

// Delay the first periodic sync (~4.04 s) for unconfirmed audio. If the
// decision comes later, catch up immediately, without resetting the encoder.
static bool accept_audio(void)
{
    if (!voice_pending) return true;
    voice_pending=false;
    return bytes<SYNC_BYTES || checkpoint();
}

static bool begin_segment(bool automatic,bool continued)
{
    if (!power_can_write()) return false;
    if (recording) {
        // REC_ON takes over the current file without dropping audio.
        if (!automatic) {
            if (!accept_audio()) return false;
            auto_recording=recording_paused=false;
        }
        return true;
    }
    if (!sd_mounted) return false;
    end_listing();
    saved=false;
    if (read_name[0] && !check(f_close(&file))) return false;
    read_name[0]=0;
    // Reserve a new name even after reset without a clock. Never truncate an
    // existing recording. Only closed, finalised files appear in BLE listings.
    char path[64];
    for (;;) {
        snprintf(filename,sizeof filename,"%010u-tf-%06u.wav",(unsigned)rtc.seconds,++clip_id);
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
    if (!continued) {
        decimator.primed=false;
        dialogue_reset(&dialogue);
    }
    sd_error=0;
    recorded_samples=samples=bytes=0;
    uint8_t header[IMA_HEADER];
    ima_header(header,0,0);
    voice_pending=automatic && !continued;
    if (voice_pending) memcpy(header,PENDING_TAG,4);
    if (!write_all(header,sizeof header)) return false;
    auto_recording=automatic;
    confirm_ticks=0;
    key_request=false;
    recording_paused=false;
    recording=1;
    return true;
}

static bool begin(bool automatic)
{
    return begin_segment(automatic,false);
}

static bool flush_block(void)
{
    if (!write_all(ima.block,IMA_BLOCK)) return false;
    ima.used=0;
    bytes+=IMA_BLOCK;
    if (!voice_pending && bytes%SYNC_BYTES==0) return checkpoint();
    return true;
}

static bool discard_audio(void)
{
    // Only the private file of the current capture. No save or list event.
    recording=0;
    recording_paused=saved=voice_pending=false;
    if (!check(f_close(&file))) return false;
    return check(f_unlink(temp_path));
}

static bool finish(void)
{
    if (!recording) return true;
    bool synced=recording_paused;
    recording_paused=false;
    if (!samples) return discard_audio();
    // A successful pause already synced the exact final image.
    if ((!synced && !checkpoint()) || !check(f_close(&file))) return false;
    if (ima.used) bytes+=IMA_BLOCK;
    char path[64];
    snprintf(path,sizeof path,PREFIX "%s",filename);
    if (!check(f_rename(temp_path,path))) return false;
    saved=true;
    recording=0;
    return true;
}

static void stop_automatic(bool reject)
{
    if (reject) {
        if (discard_audio()) ++voice_discarded;
    } else if (finish() && saved) {
        local_event(0x1d,0);
    }
}

void recorder_frame(const int32_t *words, float level, bool active, bool speech)
{
    // Block stale detector results at the recording boundary as well.
    if (bean_power.docked) active=speech=false;
    // Do not restart automatically after a manual stop or media error.
    bool rising=active && !gate_active;
    gate_active=active;
    sound_db=level>0 ? (unsigned)(level+0.5f) : 0;
    time_tick(&rtc);
    if (list_open && ++list_idle>=LIST_IDLE_FRAMES) end_listing();
    if (power_should_stop()) {
        recorder_shutdown();
        return;
    }
    if (record_toggle) {
        record_toggle=0;
        if (recording) {
            if (finish() && saved) local_event(0x1d,0);
        } else if (begin(false)) local_event(0x1b,0);
    } else if (rising && !recording && begin(true)) local_event(0x1b,0);
    if (!recording || recording_paused) return;
    // End only automatic clips on debounced VBUS. Respect an in-flight
    // takeover press and never publish a still-unconfirmed temporary file.
    if (bean_power.docked && auto_recording && !key_holds_auto) {
        stop_automatic(voice_pending);
        return;
    }
    // Count the crossing frame and include the last frame of the window.
    const unsigned window=IMA_RATE*voice_window_seconds;
    if (voice_pending && speech && samples<window && !accept_audio()) return;
    // Rotate immediately before the first frame of the new segment. A stop
    // exactly at the boundary must not create an empty successor.
    if (samples>=SEGMENT_SAMPLES) {
        bool automatic=auto_recording;
        if (!finish() || !begin_segment(automatic,true)) return;
        ++recording_segments;
    }
    for (unsigned i=0;i<DIALOGUE_FRAME;i++)
        file_pcm[i]=decimate3(&decimator,words+3*i);
    dialogue_process(&dialogue,file_pcm);
    for (unsigned i=0;i<DIALOGUE_FRAME;i++) {
        ima_push(&ima,dialogue_sample(file_pcm[i]));
        ++samples;
        if (ima.used==IMA_SAMPLES && !flush_block()) return;
    }
    recorded_samples=samples;
    // A valid short press straddling the deadline can still take over.
    if (!auto_recording || key_holds_auto) return;
    if (voice_pending && samples>=window) stop_automatic(true);
    else if (!active) stop_automatic(false);
}

bool recorder_shutdown(void)
{
    record_toggle=0;
    key_request=false;
    confirm_ticks=0;
    bool ok=finish();
    if (ok && sd_mounted && !storage_scan && rtc.state!=TIME_UNKNOWN &&
        rtc.saved!=rtc.seconds && power_can_transfer()) {
        end_listing();
        time_store(&rtc);
    }
    return ok;
}

void recorder_overrun(uint32_t dropped)
{
    // Audio gaps stop this recording, but elapsed wall time keeps advancing.
    time_advance(&rtc,dropped);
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
        return time_set(&rtc,(uint32_t)strtoul(cmd+5,NULL,10));
    }
    if (!strncmp(cmd,"VAD_DB:",7))
        return set_vad((unsigned)strtoul(cmd+7,NULL,10),voice_window_seconds);
    return false;
}

static size_t status_json(uint8_t *out)
{
    int n=snprintf((char *)out,VALUE_MAX,
        "{\"record\":\"%s\",\"sdcard\":\"%s\",\"storage\":\"eMMC\",\"sd_error\":%u,"
        "\"wifi_state\":\"OFF\",\"sound_db\":%u,\"vad_db\":%u,\"gate\":%u,"
        "\"record_seg\":%u,\"record_sec\":%u,\"record_bytes\":%u,\"record_file\":\"%s\","
        "\"mv\":%u,\"soc\":%d,\"vbus\":%u,\"stat\":%u,\"charge\":%u,\"low\":%u,"
        "\"last_io\":%u,\"lost\":%lu,\"spi_err\":%lu,\"reset\":%lu,"
        "\"time_state\":%u,\"full_hint\":%u,"
        "\"wd\":%u,\"fault\":%u,\"chg_err\":%u,\"adc_err\":%lu,\"recovered\":%u,\"dock_seq\":%lu}",
        recording ? (recording_paused ? "PAUSED":"ON"):"OFF",sd_mounted ? "MOUNTED":"NONE",sd_error,
        sound_db,threshold_db,gate_active ? 1u:0u,recording ? 1u:0u,
        recording ? samples/IMA_RATE:0u,
        recording ? bytes+IMA_HEADER+(recording_paused && ima.used ? IMA_BLOCK:0u):0u,
        recording ? filename:"",bean_power.mv,bean_power.valid ? (int)bean_power.percent:-1,
        (unsigned)bean_power.docked,bean_power.raw_stat,bean_power.charge,(unsigned)bean_power.low,
        storage_last_error,(unsigned long)bean_health.audio_lost,(unsigned long)bean_health.spi_errors,
        (unsigned long)bean_health.reset_flags,rtc.state,(unsigned)bean_power.full_hint,
        watchdog_boots,previous_fault,(unsigned)bean_power.charger_fault,
        (unsigned long)bean_power.adc_errors,storage_recovered,(unsigned long)bean_power.dock_changes);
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
            item.fsize>UINT32_MAX ||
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
    if (req[0]==2 && !power_can_transfer()) {
        if (bean_power.low) out[0]=6; // ADC unavailable is not "low battery"
        return 3;
    }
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
        if (f_size(&file)>UINT32_MAX) return 3;
        total=(unsigned)f_size(&file);
        if (offset>=total || (f_tell(&file)!=offset && !check(f_lseek(&file,offset))) ||
            !check(f_read(&file,out+15,480,&n)) || !n) return 3;
        if (list_open) list_idle=0;
        out[0]=0;
    }
    put32(out+3,offset);
    put32(out+7,total);
    put32(out+11,bean_crc(out+15,n));
    return 15+n;
}

// One directory traversal per A4 list. Legacy BEAN_FILE still provides
// the existing lexicographic "after" semantics for the older Android App.
// Return [status, size, duration, name] in one slot, with no open audio FIL.
static size_t list_entry(bool first,uint8_t *out)
{
    out[0]=recording ? 2:5;
    if (recording || !sd_mounted) return 1;
    if (first) {
        end_listing();
        if (!check(f_opendir(&list_dir,FOLDER))) return 1;
        list_open=true;
    }
    if (!list_open) return 1;
    list_idle=0;
    FILINFO item;
    for (;;) {
        if (!check(f_readdir(&list_dir,&item))) return 1;
        if (!item.fname[0]) {
            end_listing();
            out[0]=1;
            return 1;
        }
        if ((item.fattrib&AM_DIR) || !own_name(item.fname) ||
            item.fsize<IMA_HEADER || item.fsize>UINT32_MAX) continue;
        char path[64];
        snprintf(path,sizeof path,PREFIX "%.28s",item.fname);
        FIL meta;
        if (!check(f_open(&meta,path,FA_READ))) return 1;
        uint8_t h[IMA_HEADER];
        UINT got=0;
        FRESULT read_result=f_read(&meta,h,sizeof h,&got);
        FRESULT closed=f_close(&meta);
        if (!check(read_result) || !check(closed)) return 1;
        if (!bean_wav_header_ok(h,got,(uint32_t)item.fsize)) continue;
        size_t len=strlen(item.fname);
        out[0]=0;
        put32(out+1,(uint32_t)item.fsize);
        put32(out+5,get32(h+48)/IMA_RATE);
        memcpy(out+9,item.fname,len);
        return 9+len;
    }
}

static size_t poll_local(uint8_t *out)
{
    remote_ticks=75;
    out[0]=out[1]=0;
    out[2]=!recording ? 0 : recording_paused ? 2:1;
    if (key_request) {
        key_request=false;
        out[1]=0x30;
        return 3;
    }
    if (event_count) {
        LocalEvent *ev=&events[event_head];
        event_head=(event_head+1)%EVENT_SLOTS;
        --event_count;
        out[1]=ev->op;
        if (ev->op==0x45) { out[3]=ev->value; return 4; }
        if (ev->op!=0x1d) return 3;
        put32(out+3,ev->size);
        put32(out+7,ev->duration);
        size_t len=strlen(ev->name);
        memcpy(out+11,ev->name,len);
        return 11+len;
    }
    if (!recording && saved) {
        put32(out+3,IMA_HEADER+bytes);
        put32(out+7,samples/IMA_RATE);
        size_t len=strlen(filename);
        memcpy(out+11,filename,len);
        return 11+len;
    }
    return 3;
}

// Private SPI operations. The C3 handles BLE framing and virtual root paths.
// Every response begins with an explicit status, never acknowledge failed I/O.
static size_t a4_request(const uint8_t *p, size_t n, uint8_t *out)
{
    out[0]=1;
    if (!n || n>REQUEST_MAX) return 1;
    if (p[0]==BEAN_VAD) {
        if (!valid_vad_request(p+1,n-1)) return 1;
        if (n==6 && !set_vad(p[4],p[5])) return 1;
        out[0]=0;
        out[1]=(uint8_t)threshold_db;
        out[2]=(uint8_t)voice_window_seconds;
        return 3;
    }
    if (p[0]==5 && n==2 && p[1]<=1) return list_entry(p[1],out);
    if (p[0]==0x30 && n==3 && (p[1]==0xa4 || p[1]==0xa5) && p[2]<=1) {
        // A4 starts a fresh session. A5 refreshes after long transfers,
        // preserving queued events while a live session is still polling.
        if (p[1]==0xa4 || !remote_ticks) {
            event_head=event_count=double_wait=confirm_ticks=0;
            key_request=false;
            paste_mode=p[2]!=0;
        }
        return poll_local(out);
    }
    if (p[0]==0x30 && n==2 && p[1]<=1 && confirm_ticks && !key_request) {
        confirm_ticks=0;
        out[0]=(!p[1] || begin(false)) ? 0:1;
        return 1;
    }
    if (p[0]==0x12) {
        if (!power_can_write() || !sd_mounted || recording || n<2 ||
            n>29 || memchr(p+1,0,n-1)) return 1;
        char name[29],path[64];
        memcpy(name,p+1,n-1);
        name[n-1]=0;
        if (!own_name(name)) return 1;
        snprintf(path,sizeof path,PREFIX "%s",name);
        FILINFO info;
        FRESULT found=f_stat(path,&info);
        if (found==FR_NO_FILE || !check(found) || (info.fattrib & (AM_DIR|AM_RDO))) return 1;
        if (!strcmp(name,read_name)) {
            if (!check(f_close(&file))) return 1;
            read_name[0]=0;
        }
        end_listing();
        out[0]=check(f_unlink(path)) ? 0:1;
        if (!out[0] && !strcmp(name,filename)) saved=false;
        return 1;
    }
    if (p[0]==0x13 && n==5) {
        out[0]=time_set(&rtc,get32(p+1)) ? 0:1;
        return 1;
    }
    if (n!=1) return 1;
    switch (p[0]) {
    case 0x01:
        if (!bean_power.valid || bean_power.sample_bad) return 1;
        out[0]=0;
        out[1]=(uint8_t)bean_power.percent;
        out[2]=(uint8_t)bean_power.charge;
        return 3;
    case 0xe0: // Private sync admission. VBUS is debounced in power_inputs.
        out[0]=0;
        out[1]=bean_power.docked;
        out[2]=recording ? 2 : !sd_mounted ? 3 :
               (!power_can_transfer() || bean_power.charger_fault) ? 1 : 0;
        put32(out+3,bean_power.dock_changes);
        return 7;
    case 0x0b: // Internal admission check. A4 0B is sent device-to-phone only.
        out[0]=0;
        out[1]=power_can_transfer() ? 0 : bean_power.low ? 1:2;
        return 2;
    case 0x30:
        return poll_local(out);
    case 0x1a:
        out[0]=0;
        out[1]=!recording ? 0 : recording_paused ? 2:1;
        return 2;
    case 0x1b:
        if (!begin(false)) return 1;
        break;
    case 0x1c:
        if (!recording) return 1;
        // Do not acknowledge a pause before its last real sample is synced.
        if (!recording_paused && samples && !checkpoint()) return 1;
        voice_pending=auto_recording=false;
        recording_paused=true;
        break;
    case 0x1d:
        if (!recording || !finish()) return 1;
        break;
    case 0x1e:
        if (!power_can_write() || !recording || !discard_audio()) return 1;
        break;
    case 0x1f:
        if (!power_can_write() || !recording || !recording_paused) return 1;
        recording_paused=false;
        break;
    case 0x2e: {
        FATFS *fs;
        DWORD free_clusters;
        if (!sd_mounted || recording || !check(f_getfree("0:",&free_clusters,&fs))) return 1;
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
    if (op==BEAN_PAIR) {
        if (!n) recorder_pair_clear();
        else if (n==4 && get32(data)<1000000u && !power_should_stop())
            display=(PairDisplay){.active=true,.code=get32(data)};
        else { out[0]=1; return 1; }
        out[0]=0;
        return 1;
    }
    if (op==BEAN_A4) return a4_request(data,n,out);
    if (op==BEAN_STATUS && n==0) return status_json(out);
    if (op==BEAN_CONTROL) { out[0]=control(data,n) ? 0:1; return 1; }
    if (op==BEAN_FILE) return file_request(data,n,out);
    return 0;
}
