/*
 * sd_spi.c - bare-metal SPI1 SD card driver (SPI mode 0, read only)
 *
 * Initialisation follows the SD Physical Layer Simplified Specification
 * (SPI mode): >=74 clocks with CS high, CMD0, CMD8, ACMD41 (CMD55+CMD41),
 * CMD58 (CCS bit -> SDHC), CMD16(512) for byte-addressed cards.
 * NOT TESTED ON HARDWARE.
 */

#include "sd_spi.h"
#include "main.h"

/* ---------------- pins ---------------- */

#define SD_CS_PORT   GPIOB
#define SD_CS_PIN    6u         /* D10 */
#define SD_SCK_PIN   5u         /* PA5, D13, AF5 */
#define SD_MISO_PIN  6u         /* PA6, D12, AF5 */
#define SD_MOSI_PIN  7u         /* PA7, D11, AF5 */
#define SD_SPI_AF    5u

/* ---------------- SPI1 register bits ---------------- */

#define SPI_CR1_CPHA  (1u << 0)
#define SPI_CR1_CPOL  (1u << 1)
#define SPI_CR1_MSTR  (1u << 2)
#define SPI_CR1_BR_SH 3u
#define SPI_CR1_BR_MSK (7u << 3)
#define SPI_CR1_SPE   (1u << 6)
#define SPI_CR1_SSI   (1u << 8)
#define SPI_CR1_SSM   (1u << 9)
#define SPI_SR_RXNE   (1u << 0)
#define SPI_SR_TXE    (1u << 1)
#define SPI_SR_BSY    (1u << 7)

/* ---------------- SD commands ---------------- */

#define CMD0    0u
#define CMD8    8u
#define CMD9    9u
#define CMD16   16u
#define CMD17   17u
#define CMD55   55u
#define CMD58   58u
#define ACMD41  (0x80u | 41u)   /* flag 0x80: send CMD55 first */

/* ---------------- state ---------------- */

static sd_type_t s_type;
static sd_err_t  s_last_err = SD_OK;
static uint8_t   s_last_r1  = 0xFF;
static uint8_t   s_ready;
static uint8_t   s_sel_fail;    /* select() timed out (DO stuck low) */

/* ---------------- low level SPI ---------------- */

static void pin_cfg(GPIO_t *p, uint32_t n, uint32_t mode,
                    uint32_t pupd, uint32_t af)
{
    p->OTYPER  &= ~(1u << n);
    p->OSPEEDR |=  (3u << (2u * n));
    p->PUPDR    = (p->PUPDR & ~(3u << (2u * n))) | (pupd << (2u * n));

    if (mode == 2u)
    {
        if (n < 8u)
            p->AFRL = (p->AFRL & ~(0xFu << (4u * n))) | (af << (4u * n));
        else
            p->AFRH = (p->AFRH & ~(0xFu << (4u * (n - 8u)))) | (af << (4u * (n - 8u)));
    }

    p->MODER = (p->MODER & ~(3u << (2u * n))) | (mode << (2u * n));
}

static uint32_t br_for(uint32_t max_hz)
{
    /* smallest divider (2..256) giving SPI clock <= max_hz */
    for (uint32_t br = 0; br < 7u; br++)
    {
        if ((APB2_HZ >> (br + 1u)) <= max_hz)
            return br;
    }
    return 7u;
}

static void spi_set_speed(uint32_t max_hz)
{
    while (SPI1->SR & SPI_SR_BSY) { }

    SPI1->CR1 &= ~SPI_CR1_SPE;
    SPI1->CR1 = (SPI1->CR1 & ~SPI_CR1_BR_MSK) | (br_for(max_hz) << SPI_CR1_BR_SH);
    SPI1->CR1 |= SPI_CR1_SPE;
}

static void sd_hw_init(void)
{
    /* GPIOA/GPIOB clocks (also enabled by the LCD init), SPI1 clock */
    RCC_AHB1ENR |= (1u << 0) | (1u << 1);
    RCC_APB2ENR |= (1u << 12);
    (void)RCC_APB2ENR;

    /* CS: drive high before the pin becomes an output */
    SD_CS_PORT->BSRR = (1u << SD_CS_PIN);
    pin_cfg(SD_CS_PORT, SD_CS_PIN, 1u, 0u, 0u);

    /* SPI1 pins, AF5. MISO gets a pull-up so that "no card" reads 0xFF. */
    pin_cfg(GPIOA, SD_SCK_PIN,  2u, 0u, SD_SPI_AF);
    pin_cfg(GPIOA, SD_MOSI_PIN, 2u, 0u, SD_SPI_AF);
    pin_cfg(GPIOA, SD_MISO_PIN, 2u, 1u, SD_SPI_AF);

    /* Master, mode 0 (CPOL=0, CPHA=0), 8 bit, MSB first, software NSS */
    SPI1->CR1 = 0;
    SPI1->CR2 = 0;
    SPI1->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI |
                (br_for(SD_SPI_INIT_HZ_MAX) << SPI_CR1_BR_SH);
    SPI1->CR1 |= SPI_CR1_SPE;
}

static uint8_t spi_xchg(uint8_t b)
{
    while (!(SPI1->SR & SPI_SR_TXE)) { }
    *(volatile uint8_t *)&SPI1->DR = b;

    while (!(SPI1->SR & SPI_SR_RXNE)) { }
    return *(volatile uint8_t *)&SPI1->DR;
}

static void spi_rx(uint8_t *buf, uint32_t n)
{
    while (n--)
        *buf++ = spi_xchg(0xFF);
}

/* ---------------- chip select / ready ---------------- */

static void cs_low(void)  { SD_CS_PORT->BSRR = (1u << (SD_CS_PIN + 16u)); }
static void cs_high(void) { SD_CS_PORT->BSRR = (1u << SD_CS_PIN); }

static int wait_ready(uint32_t ms)
{
    uint8_t  b;
    uint32_t t0 = millis();

    do {
        b = spi_xchg(0xFF);
    } while (b != 0xFF && (millis() - t0) < ms);

    return b == 0xFF;
}

static void deselect(void)
{
    cs_high();
    spi_xchg(0xFF);             /* let the card release DO */
}

static int select_card(void)
{
    cs_low();
    spi_xchg(0xFF);

    if (wait_ready(500u))
        return 1;

    s_sel_fail = 1;
    deselect();
    return 0;
}

/* ---------------- command layer ---------------- */

static uint8_t send_cmd(uint8_t cmd, uint32_t arg)
{
    uint8_t n, res, crc;

    if (cmd & 0x80u)            /* ACMD<n> = CMD55 + CMD<n> */
    {
        cmd &= 0x7Fu;
        res = send_cmd(CMD55, 0);
        if (res > 1u)
            return res;
    }

    deselect();
    if (!select_card())
        return 0xFF;

    crc = 0x01u;                /* dummy CRC + stop bit (CRC off in SPI mode) */
    if (cmd == CMD0) crc = 0x95u;
    if (cmd == CMD8) crc = 0x87u;

    spi_xchg(0x40u | cmd);
    spi_xchg((uint8_t)(arg >> 24));
    spi_xchg((uint8_t)(arg >> 16));
    spi_xchg((uint8_t)(arg >> 8));
    spi_xchg((uint8_t)arg);
    spi_xchg(crc);

    n = 10u;                    /* R1: MSB is 0, within 8 bytes */
    do {
        res = spi_xchg(0xFF);
    } while ((res & 0x80u) && --n);

    return res;
}

static sd_err_t read_datablock(uint8_t *buf, uint32_t n)
{
    uint8_t  tok;
    uint32_t t0 = millis();

    do {
        tok = spi_xchg(0xFF);
    } while (tok == 0xFFu && (millis() - t0) < 200u);

    if (tok == 0xFFu)
        return SD_ERR_READ_TIMEOUT;

    if (tok != 0xFEu)
    {
        s_last_r1 = tok;
        return SD_ERR_READ_TOKEN;
    }

    spi_rx(buf, n);
    spi_xchg(0xFF);             /* discard CRC */
    spi_xchg(0xFF);

    return SD_OK;
}

#define FAIL(e) do { deselect(); s_ready = 0; s_last_err = (e); return (e); } while (0)

/* ---------------- public API ---------------- */

sd_err_t sd_init(void)
{
    uint8_t  r, n, ocr[4];
    uint32_t t0;

    s_ready    = 0;
    s_type     = SD_TYPE_NONE;
    s_sel_fail = 0;
    s_last_r1  = 0xFF;

    sd_hw_init();                       /* also selects the slow clock */

    /* >= 74 clock cycles with CS high and DI high (160 here) */
    cs_high();
    for (n = 0; n < 20u; n++)
        spi_xchg(0xFF);

    /* CMD0: go idle */
    r = 0xFF;
    for (n = 0; n < 3u; n++)
    {
        r = send_cmd(CMD0, 0);
        if (r == 0x01u)
            break;
    }
    s_last_r1 = r;

    if (r == 0xFFu)
        FAIL(s_sel_fail ? SD_ERR_BUSY_TIMEOUT : SD_ERR_NO_CARD);
    if (r != 0x01u)
        FAIL(SD_ERR_CMD0);

    /* CMD8: interface condition (2.7-3.6 V, check pattern 0xAA) */
    r = send_cmd(CMD8, 0x000001AAu);
    s_last_r1 = r;

    if (r == 0x01u)                                 /* SD v2 */
    {
        for (n = 0; n < 4u; n++)
            ocr[n] = spi_xchg(0xFF);

        if (ocr[2] != 0x01u || ocr[3] != 0xAAu)
            FAIL(SD_ERR_CMD8);

        /* ACMD41 with HCS, wait for the card to leave idle (<= 1 s) */
        t0 = millis();
        do {
            r = send_cmd(ACMD41, 1u << 30);
        } while (r != 0u && (millis() - t0) < 1000u);
        s_last_r1 = r;

        if (r != 0u)
            FAIL(r == 0x01u ? SD_ERR_ACMD41_TIMEOUT : SD_ERR_ACMD41);

        /* CMD58: OCR, CCS bit (bit 30) = high capacity */
        r = send_cmd(CMD58, 0);
        s_last_r1 = r;
        if (r != 0u)
            FAIL(SD_ERR_CMD58);

        for (n = 0; n < 4u; n++)
            ocr[n] = spi_xchg(0xFF);

        s_type = (ocr[0] & 0x40u) ? SD_TYPE_V2_HC : SD_TYPE_V2;
    }
    else if (r & 0x04u)                             /* illegal command: SD v1 or MMC */
    {
        r = send_cmd(ACMD41, 0);
        s_last_r1 = r;
        if (r > 1u)
            FAIL(SD_ERR_UNSUPPORTED);               /* MMC (not supported) */

        t0 = millis();
        do {
            r = send_cmd(ACMD41, 0);
        } while (r != 0u && (millis() - t0) < 1000u);
        s_last_r1 = r;

        if (r != 0u)
            FAIL(r == 0x01u ? SD_ERR_ACMD41_TIMEOUT : SD_ERR_ACMD41);

        s_type = SD_TYPE_V1;
    }
    else
    {
        FAIL(SD_ERR_CMD8);
    }

    /* Byte-addressed cards: force 512-byte blocks */
    if (s_type != SD_TYPE_V2_HC)
    {
        r = send_cmd(CMD16, 512u);
        s_last_r1 = r;
        if (r != 0u)
            FAIL(SD_ERR_CMD16);
    }

    deselect();
    spi_set_speed(SD_SPI_FAST_HZ);

    s_ready    = 1;
    s_last_err = SD_OK;
    return SD_OK;
}

sd_err_t sd_read_blocks(uint8_t *buf, uint32_t sector, uint32_t count)
{
    if (!buf || count == 0u)
        return SD_ERR_PARAM;
    if (!s_ready)
        return SD_ERR_NOT_INIT;

    while (count)
    {
        sd_err_t e = SD_OK;
        uint32_t attempt;

        for (attempt = 0; attempt < SD_READ_RETRIES; attempt++)
        {
            uint32_t addr = (s_type == SD_TYPE_V2_HC) ? sector : (sector << 9);
            uint8_t  r    = send_cmd(CMD17, addr);

            if (r != 0u)
            {
                s_last_r1 = r;
                e = SD_ERR_CMD17;
            }
            else
            {
                e = read_datablock(buf, 512u);
            }

            deselect();

            if (e == SD_OK)
                break;
        }

        if (e != SD_OK)
        {
            s_last_err = e;
            return e;
        }

        buf    += 512u;
        sector += 1u;
        count--;
    }

    return SD_OK;
}

sd_err_t sd_get_sector_count(uint32_t *sectors)
{
    uint8_t csd[16], r;
    sd_err_t e;

    if (!sectors)
        return SD_ERR_PARAM;
    if (!s_ready)
        return SD_ERR_NOT_INIT;

    r = send_cmd(CMD9, 0);
    if (r != 0u)
    {
        s_last_r1 = r;
        deselect();
        return SD_ERR_CSD;
    }

    e = read_datablock(csd, 16u);
    deselect();
    if (e != SD_OK)
        return e;

    if ((csd[0] >> 6) == 1u)            /* CSD v2.0 (SDHC/SDXC) */
    {
        uint32_t csize = ((uint32_t)(csd[7] & 0x3Fu) << 16) |
                         ((uint32_t)csd[8] << 8) | csd[9];
        *sectors = (csize + 1u) << 10;
    }
    else                                /* CSD v1.0 */
    {
        uint32_t nn = (uint32_t)(csd[5] & 15u) + ((csd[10] & 128u) >> 7) +
                      ((uint32_t)(csd[9] & 3u) << 1) + 2u;
        uint32_t csize = (uint32_t)(csd[8] >> 6) + ((uint32_t)csd[7] << 2) +
                         ((uint32_t)(csd[6] & 3u) << 10) + 1u;
        *sectors = csize << (nn - 9u);
    }

    return SD_OK;
}

sd_type_t sd_get_type(void)   { return s_type; }
int       sd_is_ready(void)   { return s_ready; }
sd_err_t  sd_last_error(void) { return s_last_err; }
uint8_t   sd_last_r1(void)    { return s_last_r1; }

const char *sd_err_text(sd_err_t e)
{
    switch (e)
    {
        case SD_OK:                 return "OK";
        case SD_ERR_NO_CARD:        return "NO CARD RESPONSE";
        case SD_ERR_BUSY_TIMEOUT:   return "DO STUCK LOW";
        case SD_ERR_CMD0:           return "CMD0 FAILED";
        case SD_ERR_CMD8:           return "CMD8 FAILED";
        case SD_ERR_ACMD41:         return "ACMD41 REJECTED";
        case SD_ERR_ACMD41_TIMEOUT: return "ACMD41 TIMEOUT";
        case SD_ERR_CMD58:          return "CMD58 FAILED";
        case SD_ERR_CMD16:          return "CMD16 FAILED";
        case SD_ERR_UNSUPPORTED:    return "UNSUPPORTED CARD";
        case SD_ERR_CMD17:          return "CMD17 REJECTED";
        case SD_ERR_READ_TOKEN:     return "BAD DATA TOKEN";
        case SD_ERR_READ_TIMEOUT:   return "READ TIMEOUT";
        case SD_ERR_CSD:            return "CMD9 FAILED";
        case SD_ERR_PARAM:          return "BAD PARAMETER";
        case SD_ERR_NOT_INIT:       return "NOT INITIALISED";
        default:                    return "UNKNOWN";
    }
}
