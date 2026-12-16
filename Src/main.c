/*
 * main.c - STM32 NUCLEO-F446RE + 3.5" ILI9486 shield: SD card JPEG slideshow
 *
 * Bare metal, no HAL. Sequence:
 *   GPIO -> TFT -> start-up screen -> SD init -> FatFs mount -> scan root
 *   directory -> slideshow (3 s per image, fit screen, wrap around).
 * Every failure is shown on the TFT with a numeric code; the firmware keeps
 * running (bad images are skipped, storage errors are retried).
 *
 * NOT TESTED ON HARDWARE.
 */

#include <stdint.h>
#include "main.h"
#include "tft.h"
#include "sd_spi.h"
#include "ff.h"
#include "jpeg_viewer.h"

/* ================= BUILD OPTIONS ================= */

/*
 * Bring-up stages (see README "Testing"):
 *   1 = SD card only: init, card type, capacity, read sector 0 (boot signature)
 *   2 = stage 1 + mount FatFs + list the JPEG files found in the root directory
 *   3 = full slideshow (default)
 *   4 = colour test pattern (RGB565 push vs tft_rect, ramps)
 */
#ifndef APP_STAGE
#define APP_STAGE           3
#endif

/* 1 = run the original graphics demo once at start-up (kept from the LCD test) */
#ifndef APP_GFX_DEMO
#define APP_GFX_DEMO        0
#endif

#define SLIDE_TIME_MS       3000u
#define ERROR_TIME_MS       2000u
#define RETRY_TIME_MS       3000u

/* ================= SystemInit / delay ================= */

/* Called by the start-up code before .data/.bss are set up: registers only. */
void SystemInit(void)
{
    /* 4 wait states (120-150 MHz at 3.3 V), prefetch + I/D cache, before speeding up */
    FLASH_ACR = 4u | (1u << 8) | (1u << 9) | (1u << 10);
    while ((FLASH_ACR & 0xFu) != 4u) { }

    /* HSI / M=8 * N=128 = 256 MHz VCO, / P=2 = 128 MHz (Q=8, R=2 unused) */
    RCC_PLLCFGR = 8u | (128u << 6) | (0u << 16) | (8u << 24) | (2u << 28);
    RCC_CR |= (1u << 24);
    while (!(RCC_CR & (1u << 25))) { }

    /* APB1 = /4 = 32 MHz, APB2 = /2 = 64 MHz, SYSCLK = PLL */
    RCC_CFGR = (5u << 10) | (4u << 13) | 2u;
    while ((RCC_CFGR & (3u << 2)) != (2u << 2)) { }
}

void delay_ms(uint32_t ms)
{
    SYST_RVR = SYSCLK_HZ / 1000u - 1u;
    SYST_CVR = 0;
    SYST_CSR = 5;

    while (ms--)
    {
        while (!(SYST_CSR & (1u << 16)));
    }
}

/* ================= polled millisecond counter (used by sd_spi.c) ================= */

uint32_t millis(void)
{
    static uint32_t ticks;
    static uint8_t  running;

    if (!running)                   /* same SysTick set-up as delay_ms() */
    {
        SYST_RVR = SYSCLK_HZ / 1000u - 1u;
        SYST_CVR = 0;
        SYST_CSR = 5;
        running = 1;
    }

    if (SYST_CSR & (1u << 16))      /* reading clears COUNTFLAG: 1 ms elapsed */
        ticks++;

    return ticks;
}

/* ================= error texts ================= */

/* The 5x7 font only has 0-9 A-Z space . : - / so texts are limited to those. */
const char *app_err_text(app_err_t e)
{
    switch (e)
    {
        case APP_OK:                   return "OK";
        case APP_ERR_SD_NO_CARD:       return "SD CARD NOT FOUND";
        case APP_ERR_SD_INIT:          return "SD INIT FAILED";
        case APP_ERR_SD_TIMEOUT:       return "SD TIMEOUT";
        case APP_ERR_FAT_MOUNT:        return "FAT MOUNT FAILED";
        case APP_ERR_EMPTY_CARD:       return "SD CARD IS EMPTY";
        case APP_ERR_NO_JPEG:          return "NO JPEG IMAGES";
        case APP_ERR_FILE_OPEN:        return "FILE OPEN ERROR";
        case APP_ERR_FILE_READ:        return "FILE READ ERROR";
        case APP_ERR_JPEG_HEADER:      return "JPEG HEADER ERROR";
        case APP_ERR_JPEG_DECODE:      return "JPEG DECODE ERROR";
        case APP_ERR_JPEG_UNSUPPORTED: return "UNSUPPORTED JPEG";
        case APP_ERR_JPEG_MEMORY:      return "JPEG POOL TOO SMALL";
        default:                       return "UNKNOWN ERROR";
    }
}

static const char *app_err_hint(app_err_t e)
{
    switch (e)
    {
        case APP_ERR_SD_NO_CARD:       return "INSERT CARD / CHECK SD WIRING";
        case APP_ERR_SD_INIT:          return "CHECK CARD AND SPI PINS";
        case APP_ERR_SD_TIMEOUT:       return "CARD BUSY OR BAD CONTACT";
        case APP_ERR_FAT_MOUNT:        return "USE FAT16 OR FAT32 MBR CARD";
        case APP_ERR_EMPTY_CARD:       return "COPY JPG FILES TO ROOT";
        case APP_ERR_NO_JPEG:          return "NEED .JPG FILES IN ROOT";
        case APP_ERR_JPEG_UNSUPPORTED: return "SAVE AS BASELINE JPEG";
        case APP_ERR_JPEG_MEMORY:      return "RAISE JV POOL SIZE";
        default:                       return "";
    }
}

/* ================= screens ================= */

static void status_line(uint16_t row, const char *s, uint16_t color)
{
    uint16_t y = (uint16_t)(150u + row * 22u);

    tft_rect(0, y, TFT_W, 18, BLACK);
    tft_text(10, y, s, color, BLACK, 2);
}

static void startup_screen(void)
{
    tft_fill(BLACK);
    tft_rect(0, 0, TFT_W, 55, BLUE);
    tft_text(20, 15, "SD JPEG VIEWER", WHITE, BLUE, 2);
    tft_text(20, 75,  "NUCLEO F446RE", WHITE, BLACK, 2);
    tft_text(20, 100, "ILI9486 320X480", CYAN, BLACK, 2);
    tft_text(20, 125, "STAGE:", YELLOW, BLACK, 1);
    tft_number(60, 125, APP_STAGE, YELLOW, BLACK, 1);

    /* proves which firmware is really running */
    tft_text(10, 300, "BUILD " __DATE__ " " __TIME__, CYAN, BLACK, 1);
    tft_text(10, 315, "SWAP RB:", CYAN, BLACK, 1);
    tft_number(70, 315, TFT_PUSH_SWAP_RB, CYAN, BLACK, 1);
    tft_text(110, 315, "INVERT:", CYAN, BLACK, 1);
    tft_number(160, 315, TFT_INVERT, CYAN, BLACK, 1);
    tft_text(190, 315, "HALF:", CYAN, BLACK, 1);
    tft_number(225, 315, TFT_PUSH_HALF_RANGE, CYAN, BLACK, 1);

    /* colour check, visible on every start: R G B bars, then white.
     * Row A: tft_push_pixels() (image path).  Row B: tft_rect() (original path). */
    {
        static const uint16_t col[4] = { 0xF800, 0x07E0, 0x001F, 0xFFFF };
        static uint16_t blk[60 * 4];

        tft_text(10, 335, "A PUSH: R G B W", WHITE, BLACK, 1);
        tft_text(10, 400, "B RECT: R G B W", WHITE, BLACK, 1);

        for (uint16_t i = 0; i < 4; i++)
        {
            for (uint16_t k = 0; k < 60u * 4u; k++)
                blk[k] = col[i];

            for (uint16_t y = 0; y < 40; y += 4)
                tft_push_pixels((uint16_t)(10 + i * 70), (uint16_t)(348 + y), 60, 4, blk);

            tft_rect((uint16_t)(10 + i * 70), 413, 60, 40, col[i]);
        }
    }
}

static void error_screen(app_err_t e, const char *file)
{
    uint16_t y = 70;

    tft_fill(BLACK);
    tft_rect(0, 0, TFT_W, 45, RED);
    tft_text(20, 12, "ERROR", WHITE, RED, 3);

    tft_text(10, y, app_err_text(e), YELLOW, BLACK, 2);
    y += 30;

    tft_text(10, y, "CODE:", WHITE, BLACK, 2);
    tft_number(80, y, (int)e, WHITE, BLACK, 2);
    y += 30;

    if (file && file[0])
    {
        tft_text(10, y, "FILE:", WHITE, BLACK, 1);
        tft_text(50, y, file, CYAN, BLACK, 1);
        y += 14;
    }

    /* detail codes of the layer that failed */
    if (e >= APP_ERR_SD_NO_CARD && e <= APP_ERR_SD_TIMEOUT)
    {
        tft_text(10, y, "SD ERR:", WHITE, BLACK, 1);
        tft_number(60, y, (int)sd_last_error(), WHITE, BLACK, 1);
        tft_text(100, y, "R1:", WHITE, BLACK, 1);
        tft_number(125, y, (int)sd_last_r1(), WHITE, BLACK, 1);
        y += 14;
        tft_text(10, y, sd_err_text(sd_last_error()), WHITE, BLACK, 1);
        y += 14;
    }
    else if (e == APP_ERR_FAT_MOUNT || e == APP_ERR_FILE_OPEN || e == APP_ERR_FILE_READ)
    {
        tft_text(10, y, "FRESULT:", WHITE, BLACK, 1);
        tft_number(70, y, (int)jv_last_fresult(), WHITE, BLACK, 1);
        tft_text(110, y, "SD ERR:", WHITE, BLACK, 1);
        tft_number(160, y, (int)sd_last_error(), WHITE, BLACK, 1);
        y += 14;
    }
    else if (e >= APP_ERR_JPEG_HEADER && e <= APP_ERR_JPEG_MEMORY)
    {
        tft_text(10, y, "JRESULT:", WHITE, BLACK, 1);
        tft_number(70, y, (int)jv_last_jresult(), WHITE, BLACK, 1);
        tft_text(110, y, "FRESULT:", WHITE, BLACK, 1);
        tft_number(170, y, (int)jv_last_fresult(), WHITE, BLACK, 1);
        y += 14;
    }

    if (app_err_hint(e)[0])
    {
        y += 6;
        tft_text(10, y, app_err_hint(e), GREEN, BLACK, 1);
    }
}

/* ================= storage ================= */

static FATFS s_fatfs;

static app_err_t sd_error_to_app(void)
{
    switch (sd_last_error())
    {
        case SD_ERR_NO_CARD:
            return APP_ERR_SD_NO_CARD;

        case SD_ERR_BUSY_TIMEOUT:
        case SD_ERR_ACMD41_TIMEOUT:
        case SD_ERR_READ_TIMEOUT:
            return APP_ERR_SD_TIMEOUT;

        default:
            return APP_ERR_SD_INIT;
    }
}

/* Initialise the card (through disk_initialize) and mount the FAT volume. */
static app_err_t storage_mount(void)
{
    FRESULT fr;

    f_mount(0, "", 0);              /* drop any previous mount ...        */
    disk_invalidate();              /* ... and force a fresh SD init      */

    fr = f_mount(&s_fatfs, "", 1);  /* opt = 1: mount now (calls disk_initialize) */

    if (fr == FR_OK)
        return APP_OK;

    if (fr == FR_NOT_READY)         /* disk_initialize() failed */
        return sd_error_to_app();

    return APP_ERR_FAT_MOUNT;       /* FR_NO_FILESYSTEM, FR_DISK_ERR, ... */
}

/* ================= bring-up stage 1: raw SD test ================= */

#if APP_STAGE == 1
static uint8_t s_sec0[512];

static app_err_t stage1_sd_test(void)
{
    uint32_t sectors = 0;
    sd_err_t e;

    disk_invalidate();
    if (sd_init() != SD_OK)
        return sd_error_to_app();

    status_line(1, "SD INIT OK", GREEN);

    switch (sd_get_type())
    {
        case SD_TYPE_V1:    status_line(2, "TYPE: SDSC V1", WHITE); break;
        case SD_TYPE_V2:    status_line(2, "TYPE: SDSC V2", WHITE); break;
        case SD_TYPE_V2_HC: status_line(2, "TYPE: SDHC/SDXC", WHITE); break;
        default:            status_line(2, "TYPE: ?", WHITE); break;
    }

    if (sd_get_sector_count(&sectors) == SD_OK)
    {
        status_line(3, "MB:", WHITE);
        tft_number(60, 150u + 3u * 22u, (int)(sectors / 2048u), WHITE, BLACK, 2);
    }
    else
        status_line(3, "CAPACITY: CMD9 FAIL", RED);

    e = sd_read_blocks(s_sec0, 0, 1);
    if (e != SD_OK)
        return APP_ERR_FILE_READ;

    if (s_sec0[510] == 0x55 && s_sec0[511] == 0xAA)
        status_line(4, "SECTOR 0: 55AA OK", GREEN);
    else
        status_line(4, "SECTOR 0: NO 55AA", YELLOW);

    return APP_OK;
}
#endif

/* ================= bring-up stage 2: list files ================= */

#if APP_STAGE == 2
static void stage2_list(void)
{
    uint16_t n = jv_count();

    status_line(1, "MOUNT OK", GREEN);
    status_line(2, "JPEG FILES:", WHITE);
    tft_number(150, 150u + 2u * 22u, (int)n, WHITE, BLACK, 2);

    for (uint16_t i = 0; i < n && i < 14u; i++)
        tft_text(10, (uint16_t)(230u + i * 16u), jv_name(i), CYAN, BLACK, 2);
}
#endif

/* ================= bring-up stage 4: colour test ================= */

#if APP_STAGE == 4
/*
 * Row 1 is drawn with tft_push_pixels() (the path used for JPEGs), row 2 with
 * tft_rect() (your original path), both from the same RGB565 constants:
 *   RED 0xF800, GREEN 0x07E0, BLUE 0x001F, YELLOW, CYAN, MAGENTA, WHITE, BLACK.
 * Row 3 is a 32-step grey ramp (push) and row 4 a red ramp (push).
 */
static void stage4_colour_test(void)
{
    static const uint16_t col[8] = { 0xF800, 0x07E0, 0x001F, 0xFFE0,
                                     0x07FF, 0xF81F, 0xFFFF, 0x0000 };
    static uint16_t blk[40 * 4];

    tft_fill(BLACK);

    tft_text(5, 5, "PUSH PIXELS: R G B Y C M W K", WHITE, BLACK, 1);
    for (uint16_t i = 0; i < 8; i++)
    {
        for (uint16_t k = 0; k < 40 * 4; k++) blk[k] = col[i];
        for (uint16_t y = 0; y < 60; y += 4)
            tft_push_pixels((uint16_t)(i * 40), (uint16_t)(20 + y), 40, 4, blk);
    }

    tft_text(5, 95, "TFT RECT: SAME ORDER", WHITE, BLACK, 1);
    for (uint16_t i = 0; i < 8; i++)
        tft_rect((uint16_t)(i * 40), 110, 40, 60, col[i]);

    /* Channel ramps through the ORIGINAL tft_rect() path, 32 steps each.
     * A healthy bus gives smooth black -> full colour. A dead data line makes
     * a ramp top out early or repeat itself (sawtooth). */
    tft_text(5, 185, "RED RAMP 0-31", WHITE, BLACK, 1);
    tft_text(5, 235, "GREEN RAMP 0-31", WHITE, BLACK, 1);
    tft_text(5, 285, "BLUE RAMP 0-31", WHITE, BLACK, 1);
    tft_text(5, 335, "GREY RAMP 0-31", WHITE, BLACK, 1);

    for (uint16_t i = 0; i < 32; i++)
    {
        uint16_t r = (uint16_t)(i << 11);
        uint16_t g = (uint16_t)((i * 2u) << 5);
        uint16_t b = (uint16_t)i;

        tft_rect((uint16_t)(i * 10), 197, 10, 30, r);
        tft_rect((uint16_t)(i * 10), 247, 10, 30, g);
        tft_rect((uint16_t)(i * 10), 297, 10, 30, b);
        tft_rect((uint16_t)(i * 10), 347, 10, 30, (uint16_t)(r | g | b));
    }
}
#endif

/* ================= bring-up stage 5: data-bit test ================= */

#if APP_STAGE == 5
/*
 * One row per RGB565 bit (15..0), all drawn with the ORIGINAL tft_rect().
 *   left box  : only that bit set      (bit15-11 = red, 10-5 = green, 4-0 = blue)
 *   middle box: white with only that bit CLEARED
 * A bit that never reaches the panel (open / shorted / swapped bus line) shows
 * up as a box with the wrong colour or brightness. Photograph the whole screen.
 */
static void stage5_bit_test(void)
{
    tft_fill(BLACK);
    tft_text(5, 3, "BIT TEST: ONLY BIT / WHITE MINUS BIT", WHITE, BLACK, 1);
    for (int k = 15; k >= 0; k--)
    {
        uint16_t y = (uint16_t)(20 + (15 - k) * 28);
        uint16_t one = (uint16_t)(1u << k);
        tft_number(5, (uint16_t)(y + 8), k, WHITE, BLACK, 1);
        tft_rect(40, y, 110, 24, one);
        tft_rect(170, y, 110, 24, (uint16_t)(0xFFFFu & ~one));
    }
}
#endif

/* ================= original graphics demo (kept) ================= */

#if APP_GFX_DEMO
static void graphics_demo(void)
{
    tft_fill(BLACK);

    /* Header */
    tft_rect(0, 0, 320, 55, BLUE);

    tft_text(20, 15, "STM32 TFT TEST",
             WHITE, BLUE, 2);

    /* Text */
    tft_text(20, 75, "DISPLAY WORKING",
             GREEN, BLACK, 2);

    tft_text(20, 115, "NUCLEO F446RE",
             WHITE, BLACK, 2);

    /* Number */
    tft_text(20, 160, "VALUE:",
             YELLOW, BLACK, 2);

    tft_number(115, 160, 12345,
               CYAN, BLACK, 2);

    /* Rectangles */
    tft_outline(15, 210, 130, 90, RED);
    tft_outline(170, 210, 130, 90, GREEN);

    /* Diagonal lines */
    tft_line(15, 320, 300, 450, MAGENTA);
    tft_line(300, 320, 15, 450, YELLOW);

    /* RGB color blocks */
    tft_rect(20, 455, 40, 20, RED);
    tft_rect(70, 455, 40, 20, GREEN);
    tft_rect(120, 455, 40, 20, BLUE);
}
#endif

/* ================= MAIN ================= */

int main(void)
{
    tft_gpio_init();                /* 1. MCU GPIO (LCD pins, clocks) */
    tft_init();                     /* 2. TFT                         */
    tft_invert(TFT_INVERT);         /*    panel inversion (see tft.h) */

#if APP_GFX_DEMO
    graphics_demo();
    delay_ms(3000);
#endif

    startup_screen();               /* 3. start-up screen             */
    delay_ms(6000);                 /* time to photograph the start-up screen */

#if APP_STAGE == 5
    for (;;)
        stage5_bit_test();
#endif

#if APP_STAGE == 4
    for (;;)                        /* redraws continuously: press/wiggle the shield headers and watch */
        stage4_colour_test();
#endif

    for (;;)
    {
        app_err_t err;

#if APP_STAGE == 1
        status_line(0, "SD TEST...", YELLOW);
        err = stage1_sd_test();
        if (err != APP_OK)
            error_screen(err, 0);
        for (;;) { }                /* diagnostic screen stays */
#else
        status_line(0, "SD INIT + MOUNT...", YELLOW);     /* 4./5. SD init + FatFs mount */
        err = storage_mount();

        if (err == APP_OK)
        {
            status_line(0, "SCANNING ROOT DIR...", YELLOW);   /* 6. scan */
            err = jv_scan();
        }

        if (err != APP_OK)
        {
            error_screen(err, 0);
            delay_ms(RETRY_TIME_MS);
            continue;               /* retry everything (card may be inserted now) */
        }

#if APP_STAGE == 2
        stage2_list();
        for (;;) { }
#else
        {
            uint16_t count = jv_count();
            uint16_t idx   = 0;
            uint16_t fails = 0;     /* consecutive failures */

            status_line(0, "STARTING SLIDESHOW", GREEN);
            delay_ms(500);

            for (;;)                /* 7./8. decoder + sequential display */
            {
                err = jv_show(idx);

                if (err == APP_OK)
                {
                    fails = 0;
                    delay_ms(SLIDE_TIME_MS);
                }
                else
                {
                    fails++;
                    error_screen(err, jv_name(idx));      /* 9. report, skip, continue */
                    delay_ms(ERROR_TIME_MS);
                }

                if (++idx >= count)
                    idx = 0;        /* restart from the first image */

                /* Every image of a full pass failed (card removed, corrupt
                 * card ...): do not spin, re-initialise and rescan instead. */
                if (fails >= count)
                    break;
            }
        }
#endif
#endif
    }
}
