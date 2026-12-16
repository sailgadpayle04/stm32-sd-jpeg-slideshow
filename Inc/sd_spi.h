/*
 * sd_spi.h - bare-metal SPI1 SD card driver (SPI mode, read only)
 *
 * Pins (Arduino header, ASSUMED - verify continuity, see README):
 *   SD_CS   PB6 (D10)  GPIO output
 *   SD_DI   PA7 (D11)  SPI1_MOSI  AF5
 *   SD_DO   PA6 (D12)  SPI1_MISO  AF5 (internal pull-up enabled)
 *   SD_SCK  PA5 (D13)  SPI1_SCK   AF5
 */
#ifndef SD_SPI_H
#define SD_SPI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SD_SPI_INIT_HZ_MAX   400000u    /* identification clock <= 400 kHz */
#define SD_SPI_FAST_HZ       4000000u   /* data clock after init (raise to 8 MHz if wiring is clean) */
#define SD_READ_RETRIES      3u

typedef enum {
    SD_OK = 0,
    SD_ERR_NO_CARD,          /* CMD0: no response (bus idles high)             */
    SD_ERR_BUSY_TIMEOUT,     /* DO held low / card never became ready          */
    SD_ERR_CMD0,             /* CMD0 answered, but not with "idle"             */
    SD_ERR_CMD8,             /* CMD8 voltage / echo mismatch                   */
    SD_ERR_ACMD41,           /* ACMD41 rejected                                */
    SD_ERR_ACMD41_TIMEOUT,   /* card still idle after 1 s                      */
    SD_ERR_CMD58,            /* OCR read failed                                */
    SD_ERR_CMD16,            /* set block length failed (SDSC)                 */
    SD_ERR_UNSUPPORTED,      /* MMC / unknown card type                        */
    SD_ERR_CMD17,            /* read command rejected                          */
    SD_ERR_READ_TOKEN,       /* bad data token / data error token              */
    SD_ERR_READ_TIMEOUT,     /* data token never arrived                       */
    SD_ERR_CSD,              /* CMD9 failed                                    */
    SD_ERR_PARAM,
    SD_ERR_NOT_INIT
} sd_err_t;

typedef enum {
    SD_TYPE_NONE = 0,
    SD_TYPE_V1,              /* SDSC, byte addressing                          */
    SD_TYPE_V2,              /* SDSC v2, byte addressing                       */
    SD_TYPE_V2_HC            /* SDHC / SDXC, block addressing                  */
} sd_type_t;

/* Full card initialisation (power-up clocks, CMD0/8/55/ACMD41/58/16). */
sd_err_t sd_init(void);

/* Read 'count' 512-byte sectors with CMD17 (one command per sector). */
sd_err_t sd_read_blocks(uint8_t *buf, uint32_t sector, uint32_t count);

/* Card capacity in 512-byte sectors (CMD9). */
sd_err_t sd_get_sector_count(uint32_t *sectors);

sd_type_t   sd_get_type(void);
int         sd_is_ready(void);
sd_err_t    sd_last_error(void);   /* error of the last failed operation  */
uint8_t     sd_last_r1(void);      /* last R1 response seen on a failure  */
const char *sd_err_text(sd_err_t e);

#ifdef __cplusplus
}
#endif

#endif /* SD_SPI_H */
