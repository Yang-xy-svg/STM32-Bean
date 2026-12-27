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
DSTATUS disk_status(BYTE d) { return d || !present ? STA_NOINIT : 0; }
DSTATUS disk_initialize(BYTE d) { return disk_status(d); }
DRESULT disk_read(BYTE d,BYTE *out,LBA_t l,UINT n)
{
    if (disk_status(d) || l>=SECTORS || n>SECTORS-l) return RES_ERROR;
    memcpy(out,disk[l],512*n);
    return RES_OK;
}
DRESULT disk_write(BYTE d,const BYTE *in,LBA_t l,UINT n)
{
    if (disk_status(d) || l>=SECTORS || n>SECTORS-l) return RES_ERROR;
    memcpy(disk[l],in,512*n);
    return RES_OK;
}
DRESULT disk_ioctl(BYTE d,BYTE cmd,void *data)
{
    if (disk_status(d)) return RES_NOTRDY;
    if (cmd==GET_SECTOR_COUNT) *(LBA_t*)data=SECTORS;
    else if (cmd==GET_BLOCK_SIZE) *(DWORD*)data=1;
    else if (cmd!=CTRL_SYNC) return RES_PARERR;
    return RES_OK;
}
void test_disk_format(int exfat)
{
    present=1;
    MKFS_PARM opts={(BYTE)((exfat ? FM_EXFAT:FM_FAT32)|FM_SFD),1,1,0,512};
    BYTE work[4096];
    assert(f_mkfs("0:",&opts,work,sizeof work)==FR_OK);
}
void test_disk_remove(void) { present=0; }

