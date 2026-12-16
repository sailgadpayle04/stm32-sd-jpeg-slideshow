/*
 * diskio.c - FatFs R0.16 low level disk I/O glue for the SPI SD card driver.
 *
 * Replaces the ChaN skeleton (which does not compile as delivered: it includes
 * platform.h / storage.h and uses DEV_RAM that it never defines).
 * Signatures match the supplied diskio.h (LBA_t, BYTE, UINT, DRESULT, DSTATUS).
 * Read-only application: with FF_FS_READONLY = 1 disk_write() is not built.
 */

#include "ff.h"
#include "diskio.h"
#include "sd_spi.h"
#include "main.h"

#define DEV_SD   0      /* the only volume (FF_VOLUMES = 1) */

/* Card type flags for MMC_GET_TYPE (same values as ChaN's reference) */
#define CT_SD1   0x02u
#define CT_SD2   0x04u
#define CT_BLOCK 0x08u

static volatile DSTATUS s_stat = STA_NOINIT;

/* FatFs does not declare get_fattime() when FF_FS_READONLY = 1; the task asks
 * for it, so it is provided anyway (fixed time stamp, no RTC on this board). */
DWORD get_fattime(void);

DWORD get_fattime(void)
{
    /* 2025-01-01 00:00:00 */
    return ((DWORD)(2025u - 1980u) << 25) | (1ul << 21) | (1ul << 16);
}

void disk_invalidate(void)
{
    s_stat = STA_NOINIT;
}

DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv != DEV_SD)
        return STA_NOINIT;

    return s_stat;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    if (pdrv != DEV_SD)
        return STA_NOINIT;

    if (sd_init() == SD_OK)
        s_stat = 0;
    else if (sd_last_error() == SD_ERR_NO_CARD)
        s_stat = STA_NOINIT | STA_NODISK;
    else
        s_stat = STA_NOINIT;

    return s_stat;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv != DEV_SD || !buff || count == 0)
        return RES_PARERR;

    if (s_stat & STA_NOINIT)
        return RES_NOTRDY;

    return (sd_read_blocks(buff, (uint32_t)sector, (uint32_t)count) == SD_OK)
               ? RES_OK : RES_ERROR;
}

#if FF_FS_READONLY == 0
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv; (void)buff; (void)sector; (void)count;
    return RES_WRPRT;           /* write access deliberately not implemented */
}
#endif

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv != DEV_SD)
        return RES_PARERR;

    if (s_stat & STA_NOINIT)
        return RES_NOTRDY;

    switch (cmd)
    {
        case CTRL_SYNC:
            return RES_OK;                      /* nothing is ever cached */

        case GET_SECTOR_COUNT:
        {
            uint32_t n;
            if (!buff || sd_get_sector_count(&n) != SD_OK)
                return RES_ERROR;
            *(LBA_t *)buff = (LBA_t)n;
            return RES_OK;
        }

        case GET_SECTOR_SIZE:
            if (!buff) return RES_PARERR;
            *(WORD *)buff = 512;
            return RES_OK;

        case GET_BLOCK_SIZE:
            if (!buff) return RES_PARERR;
            *(DWORD *)buff = 1;                 /* unknown erase block size */
            return RES_OK;

        case MMC_GET_TYPE:
        {
            BYTE t = 0;
            if (!buff) return RES_PARERR;
            switch (sd_get_type())
            {
                case SD_TYPE_V1:    t = CT_SD1;               break;
                case SD_TYPE_V2:    t = CT_SD2;               break;
                case SD_TYPE_V2_HC: t = CT_SD2 | CT_BLOCK;    break;
                default:            t = 0;                    break;
            }
            *(BYTE *)buff = t;
            return RES_OK;
        }

        default:
            return RES_PARERR;
    }
}
