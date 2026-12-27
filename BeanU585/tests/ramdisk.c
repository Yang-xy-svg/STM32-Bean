// Host tests only. All disk operations use this process's memory.
#ifndef BEAN_TEST_DISK
#error Do not include this backend in the target
#endif
#include "ff.h"
#include "diskio.h"
#include <string.h>
#include <assert.h>

enum { SECTORS=98304 };
static BYTE disk[SECTORS][512];
static int present;
static LBA_t capacity=SECTORS;
static int fill_byte;
unsigned test_write_calls;
void (*test_last_sector_hook)(void);
static int cut_after=-1;
static int fail_sync;
void test_disk_fail_next_sync(void) { fail_sync=1; }
void test_disk_cut_after(int successful_writes) { cut_after=successful_writes; }
void test_disk_blank(int fill,int foreign)
{
    capacity=SECTORS;
    cut_after=-1;
    fail_sync=0;
    fill_byte=fill;
    memset(disk,fill,sizeof disk);
    if (foreign) disk[SECTORS-1][511]^=0x5a;
    test_write_calls=0;
    present=1;
}
// A virtual 4 GiB drive. FAT32 metadata and the small test recording
// stay within the first 48 MiB. All other sectors are blank and read-only.
void test_disk_large(void)
{
    test_disk_blank(0,0);
    capacity=8388608u;
}
void test_disk_restore(void) { present=1; }
DSTATUS disk_status(BYTE d) { return d || !present ? STA_NOINIT : 0; }
DSTATUS disk_initialize(BYTE d) { return disk_status(d); }
DRESULT disk_read(BYTE d,BYTE *out,LBA_t l,UINT n)
{
    if (disk_status(d) || l>=capacity || n>capacity-l) return RES_ERROR;
    if (l>=SECTORS) memset(out,fill_byte,512*n);
    else {
        if (n>SECTORS-l) return RES_ERROR;
        memcpy(out,disk[l],512*n);
    }
    if (test_last_sector_hook && l+n==capacity) test_last_sector_hook();
    return RES_OK;
}
DRESULT disk_write(BYTE d,const BYTE *in,LBA_t l,UINT n)
{
    if (disk_status(d) || l>=SECTORS || n>SECTORS-l) return RES_ERROR;
    if (cut_after==0) {
        present=0;
        cut_after=-1;
        return RES_ERROR;
    }
    if (cut_after>0) --cut_after;
    ++test_write_calls;
    memcpy(disk[l],in,512*n);
    return RES_OK;
}
DRESULT disk_ioctl(BYTE d,BYTE cmd,void *data)
{
    if (disk_status(d)) return RES_NOTRDY;
    if (cmd==CTRL_SYNC && fail_sync) {
        fail_sync=0;
        return RES_ERROR;
    }
    if (cmd==GET_SECTOR_COUNT) *(LBA_t*)data=capacity;
    else if (cmd==GET_BLOCK_SIZE) *(DWORD*)data=1;
    else if (cmd!=CTRL_SYNC) return RES_PARERR;
    return RES_OK;
}
void test_disk_format(int exfat)
{
    capacity=SECTORS;
    cut_after=-1;
    present=1;
    fail_sync=0;
    MKFS_PARM opts={(BYTE)((exfat ? FM_EXFAT:FM_FAT32)|FM_SFD),1,1,0,512};
    BYTE work[4096];
    assert(f_mkfs("0:",&opts,work,sizeof work)==FR_OK);
}
void test_disk_remove(void) { present=0; }

