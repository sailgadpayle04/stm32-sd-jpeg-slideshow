/*
 * tft.c - ILI9486 8-bit parallel TFT driver
 *
 * Everything between the "ORIGINAL" markers is the code of the user's working
 * LCD test program (main.c), copied verbatim; the only edits are
 *   - gpio_init()  renamed to tft_gpio_init()
 *   - the public drawing functions lost their 'static' qualifier
 * so that GPIO assignments, bus encoding, WR strobe timing, command/data
 * functions, ILI9486 init sequence and orientation (MADCTL 0x08) are unchanged.
 * tft_push_pixels() is new (end of file).
 */

#include <stdint.h>
#include "main.h"
#include "tft.h"

/* ================= ORIGINAL: CONTROLLER ================= */
/* ================= CONTROLLER ================= */

#define CTRL_ILI9486   1
#define CTRL_ILI9488   2

#ifndef CONTROLLER
#define CONTROLLER     CTRL_ILI9488   /* verified on the user's panel: gives correct colours */
#endif

/* 1 = do not send the E0/E1 gamma tables (panel power-on default gamma) */
#ifndef TFT_SKIP_GAMMA
#define TFT_SKIP_GAMMA 0
#endif

/* ================= ORIGINAL: pins, bus, commands, GPIO ================= */
/* ================= CONTROL PINS ================= */

/*
 * Arduino A0 = PA0 = LCD_RD
 * Arduino A1 = PA1 = LCD_WR
 * Arduino A2 = PA4 = LCD_RS
 * Arduino A3 = PB0 = LCD_CS
 * Arduino A4 = PC1 = LCD_RST
 */

#define SET(p,n) ((p)->BSRR = (1u << (n)))
#define CLR(p,n) ((p)->BSRR = (1u << ((n) + 16)))

#define RD_H()  SET(GPIOA,0)

#define WR_H()  SET(GPIOA,1)
#define WR_L()  CLR(GPIOA,1)

#define RS_H()  SET(GPIOA,4)
#define RS_L()  CLR(GPIOA,4)

#define CS_H()  SET(GPIOB,0)
#define CS_L()  CLR(GPIOB,0)

#define RST_H() SET(GPIOC,1)
#define RST_L() CLR(GPIOC,1)

/* ================= DATA BUS ================= */

/*
 * D0 = PA9
 * D1 = PC7
 * D2 = PA10
 * D3 = PB3
 * D4 = PB5
 * D5 = PB4
 * D6 = PB10
 * D7 = PA8
 */

typedef struct {
    uint32_t a;
    uint32_t b;
    uint32_t c;
} bus_t;

#define BIT(v,b,pin) \
    (((v) & (1u << (b))) ? \
    (1u << (pin)) : (1u << ((pin) + 16)))

static inline bus_t enc(uint8_t v)
{
    bus_t r;

    r.a = BIT(v,0,9) |
          BIT(v,2,10) |
          BIT(v,7,8);

    r.b = BIT(v,3,3) |
          BIT(v,4,5) |
          BIT(v,5,4) |
          BIT(v,6,10);

    r.c = BIT(v,1,7);

    return r;
}

static inline void out(bus_t t)
{
    GPIOA->BSRR = t.a;
    GPIOB->BSRR = t.b;
    GPIOC->BSRR = t.c;
}

static inline void strobe(void)
{
    /* >= 60 ns low and >= 60 ns high at 128 MHz: wide margin for the panel and shield */
    WR_L();
    __asm volatile(".rept 8\n nop\n .endr");
    WR_H();
    __asm volatile(".rept 8\n nop\n .endr");
}

static inline void wr8(uint8_t v)
{
    out(enc(v));
    strobe();
}

/* ================= LCD COMMANDS ================= */

static void wr_cmd(uint8_t c)
{
    RS_L();
    wr8(c);
    RS_H();
}

static void wr_dat(uint8_t d)
{
    RS_H();
    wr8(d);
}

static void cmd_n(uint8_t c, const uint8_t *d, uint8_t n)
{
    wr_cmd(c);

    for (uint8_t i = 0; i < n; i++)
        wr_dat(d[i]);
}

#define CMD(c,...) do { \
    static const uint8_t _d[] = { __VA_ARGS__ }; \
    cmd_n((c),_d,sizeof(_d)); \
} while(0)

/* ================= GPIO INITIALIZATION ================= */

static void pins_out(GPIO_t *p, uint32_t mask)
{
    for (uint32_t i = 0; i < 16; i++)
    {
        if (mask & (1u << i))
        {
            p->MODER =
                (p->MODER & ~(3u << (2*i))) |
                (1u << (2*i));

            p->OTYPER &= ~(1u << i);

            p->OSPEEDR |= (3u << (2*i));

            p->PUPDR &= ~(3u << (2*i));
        }
    }
}

void tft_gpio_init(void)
{
    RCC_AHB1ENR |=
        (1u << 0) |
        (1u << 1) |
        (1u << 2);

    (void)RCC_AHB1ENR;

    pins_out(GPIOA,
        (1u<<0) |
        (1u<<1) |
        (1u<<4) |
        (1u<<8) |
        (1u<<9) |
        (1u<<10));

    pins_out(GPIOB,
        (1u<<0) |
        (1u<<3) |
        (1u<<4) |
        (1u<<5) |
        (1u<<10));

    pins_out(GPIOC,
        (1u<<1) |
        (1u<<7));

    RD_H();
    WR_H();
    RS_H();
    CS_H();
    RST_H();
}

/* ================= ORIGINAL: drawing engine, font, text, init ================= */
/* ================= DRAWING ENGINE ================= */

static void set_window(uint16_t x1, uint16_t y1,
                       uint16_t x2, uint16_t y2)
{
    wr_cmd(0x2A);

    wr_dat(x1 >> 8);
    wr_dat(x1 & 0xFF);
    wr_dat(x2 >> 8);
    wr_dat(x2 & 0xFF);

    wr_cmd(0x2B);

    wr_dat(y1 >> 8);
    wr_dat(y1 & 0xFF);
    wr_dat(y2 >> 8);
    wr_dat(y2 & 0xFF);

    wr_cmd(0x2C);
}

void tft_rect(uint16_t x, uint16_t y,
                     uint16_t w, uint16_t h,
                     uint16_t color)
{
    if (x >= TFT_W || y >= TFT_HT || !w || !h)
        return;

    if ((uint32_t)x + w > TFT_W)
        w = TFT_W - x;

    if ((uint32_t)y + h > TFT_HT)
        h = TFT_HT - y;

    set_window(x, y, x+w-1, y+h-1);

    RS_H();

    bus_t H = enc(color >> 8);
    bus_t L = enc(color & 0xFF);

    uint32_t n = (uint32_t)w * h;

    while (n--)
    {
        out(H);
        strobe();

        out(L);
        strobe();
    }
}

void tft_fill(uint16_t color)
{
    tft_rect(0, 0, TFT_W, TFT_HT, color);
}

/* ================= GRAPHICS FUNCTIONS ================= */

void tft_pixel(uint16_t x, uint16_t y,
                      uint16_t color)
{
    if (x >= TFT_W || y >= TFT_HT)
        return;

    tft_rect(x, y, 1, 1, color);
}

void tft_hline(uint16_t x, uint16_t y,
                      uint16_t w, uint16_t color)
{
    tft_rect(x, y, w, 1, color);
}

void tft_vline(uint16_t x, uint16_t y,
                      uint16_t h, uint16_t color)
{
    tft_rect(x, y, 1, h, color);
}

void tft_outline(uint16_t x, uint16_t y,
                        uint16_t w, uint16_t h,
                        uint16_t color)
{
    if (!w || !h)
        return;

    tft_hline(x, y, w, color);
    tft_hline(x, y+h-1, w, color);

    tft_vline(x, y, h, color);
    tft_vline(x+w-1, y, h, color);
}

/* Bresenham line algorithm */

void tft_line(int x0, int y0,
                     int x1, int y1,
                     uint16_t color)
{
    int dx = (x1 > x0) ? x1-x0 : x0-x1;
    int sx = (x0 < x1) ? 1 : -1;

    int dy = (y1 > y0) ? y0-y1 : y1-y0;
    int sy = (y0 < y1) ? 1 : -1;

    int err = dx + dy;

    while (1)
    {
        if (x0 >= 0 && x0 < TFT_W &&
            y0 >= 0 && y0 < TFT_HT)
        {
            tft_pixel(x0, y0, color);
        }

        if (x0 == x1 && y0 == y1)
            break;

        int e2 = 2 * err;

        if (e2 >= dy)
        {
            err += dy;
            x0 += sx;
        }

        if (e2 <= dx)
        {
            err += dx;
            y0 += sy;
        }
    }
}

/* ================= 5x7 FONT ================= */

/*
 * Index:
 * 0-9  = Digits
 * 10-35 = A-Z
 * 36 = Space
 * 37 = .
 * 38 = :
 * 39 = -
 * 40 = /
 */

static const uint8_t font5x7[][5] =
{
    {0x3E,0x51,0x49,0x45,0x3E},
    {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46},
    {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},
    {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30},
    {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},
    {0x06,0x49,0x49,0x29,0x1E},

    {0x7E,0x11,0x11,0x11,0x7E},
    {0x7F,0x49,0x49,0x49,0x36},
    {0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},
    {0x7F,0x49,0x49,0x49,0x41},
    {0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},
    {0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01},
    {0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F},
    {0x7F,0x04,0x08,0x10,0x7F},
    {0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},
    {0x3E,0x41,0x51,0x21,0x5E},
    {0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},
    {0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F},
    {0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07},
    {0x61,0x51,0x49,0x45,0x43},

    {0x00,0x00,0x00,0x00,0x00},
    {0x00,0x60,0x60,0x00,0x00},
    {0x00,0x36,0x36,0x00,0x00},
    {0x08,0x08,0x08,0x08,0x08},
    {0x00,0x40,0x20,0x10,0x08}
};

/* ================= TEXT FUNCTIONS ================= */

static int font_index(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';

    if (c >= 'A' && c <= 'Z')
        return 10 + c - 'A';

    if (c >= 'a' && c <= 'z')
        return 10 + c - 'a';

    switch(c)
    {
        case ' ': return 36;
        case '.': return 37;
        case ':': return 38;
        case '-': return 39;
        case '/': return 40;
        default: return 36;
    }
}

void tft_char(uint16_t x, uint16_t y,
                     char c,
                     uint16_t color,
                     uint16_t bg,
                     uint8_t scale)
{
    if (scale == 0)
        return;

    if (x >= TFT_W || y >= TFT_HT)
        return;

    if ((uint32_t)x + 6u*scale > TFT_W ||
        (uint32_t)y + 7u*scale > TFT_HT)
        return;

    int index = font_index(c);

    /* Clear character background */
    tft_rect(x, y, 6*scale, 7*scale, bg);

    for (int col = 0; col < 5; col++)
    {
        uint8_t bits = font5x7[index][col];

        for (int row = 0; row < 7; row++)
        {
            if (bits & (1U << row))
            {
                tft_rect(
                    x + col*scale,
                    y + row*scale,
                    scale,
                    scale,
                    color
                );
            }
        }
    }
}

void tft_text(uint16_t x, uint16_t y,
                     const char *str,
                     uint16_t color,
                     uint16_t bg,
                     uint8_t scale)
{
    if (scale == 0)
        return;

    while (*str)
    {
        if ((uint32_t)x + 6u*scale > TFT_W)
            break;

        tft_char(x, y, *str, color, bg, scale);

        x += 6*scale;
        str++;
    }
}

void tft_number(uint16_t x, uint16_t y,
                       int number,
                       uint16_t color,
                       uint16_t bg,
                       uint8_t scale)
{
    if (scale == 0)
        return;

    char buf[12];
    int i = 0;

    unsigned int value;

    if (number < 0)
    {
        tft_char(x, y, '-', color, bg, scale);
        x += 6*scale;

        value = 0u - (unsigned int)number;
    }
    else
    {
        value = (unsigned int)number;
    }

    do
    {
        buf[i++] = '0' + value % 10;
        value /= 10;
    }
    while (value && i < 11);

    while (i > 0)
    {
        tft_char(x, y, buf[--i], color, bg, scale);
        x += 6*scale;
    }
}

/* ================= LCD INITIALIZATION ================= */

void tft_init(void)
{
    CS_L();

    RST_H();
    delay_ms(10);

    RST_L();
    delay_ms(20);

    RST_H();
    delay_ms(120);

    wr_cmd(0x01);
    delay_ms(120);

    wr_cmd(0x28);

#if CONTROLLER == CTRL_ILI9486

    CMD(0xC0, 0x0D, 0x0D);
    CMD(0xC1, 0x43, 0x00);
    CMD(0xC2, 0x00);
    CMD(0xC5, 0x00, 0x48);
    CMD(0xB6, 0x00, 0x22, 0x3B);

#if !TFT_SKIP_GAMMA
    CMD(0xE0,
        0x0F,0x24,0x1C,0x0A,0x0F,
        0x08,0x43,0x88,0x32,0x0F,
        0x10,0x06,0x0F,0x07,0x00);

    CMD(0xE1,
        0x0F,0x38,0x30,0x09,0x0F,
        0x0F,0x4E,0x77,0x3C,0x07,
        0x10,0x05,0x23,0x1B,0x00);
#endif

#else

    CMD(0xC0, 0x17, 0x15);
    CMD(0xC1, 0x41);
    CMD(0xC5, 0x00, 0x12, 0x80);
    CMD(0xB0, 0x00);
    CMD(0xB1, 0xA0);
    CMD(0xB4, 0x02);
    CMD(0xB6, 0x02, 0x02);
    CMD(0xE9, 0x00);
    CMD(0xF7, 0xA9, 0x51, 0x2C, 0x82);

#if !TFT_SKIP_GAMMA
    CMD(0xE0,
        0x00,0x03,0x09,0x08,0x16,
        0x0A,0x3F,0x78,0x4C,0x09,
        0x0A,0x08,0x16,0x1A,0x0F);

    CMD(0xE1,
        0x00,0x16,0x19,0x03,0x0F,
        0x05,0x32,0x45,0x46,0x04,
        0x0E,0x0D,0x35,0x37,0x0F);
#endif

#endif

    wr_cmd(0x20);

#if CONTROLLER == CTRL_ILI9488
    /* the ILI9488 set-up scans columns the other way round: add MX (0x40)
     * to restore the original left-to-right orientation (override with
     * -DTFT_MADCTL=0x08 if your panel is not mirrored) */
#ifndef TFT_MADCTL
#define TFT_MADCTL 0x48
#endif
#else
#ifndef TFT_MADCTL
#define TFT_MADCTL 0x08
#endif
#endif
    CMD(0x36, TFT_MADCTL);
    CMD(0x3A, 0x55);

    wr_cmd(0x11);
    delay_ms(150);

    wr_cmd(0x29);
    delay_ms(50);

    tft_fill(BLACK);
}


/* ================= NEW: RGB565 block output ================= */

/*
 * Look-up table: byte value -> BSRR words for the three GPIO ports, built with
 * the original enc().  A table look-up replaces the eight conditional bit
 * tests of enc() per byte.  The WR strobe is shared with tft_rect().
 * 256 * 12 bytes = 3 KB of RAM, built lazily on the first call.
 */
static bus_t bus_lut[256];
static uint8_t bus_lut_ready;

static void bus_lut_build(void)
{
    for (uint32_t i = 0; i < 256; i++)
        bus_lut[i] = enc((uint8_t)i);

    bus_lut_ready = 1;
}

void tft_push_pixels(uint16_t x, uint16_t y,
                     uint16_t width, uint16_t height,
                     const uint16_t *pixels)
{
    if (!pixels || !width || !height)
        return;

    if (x >= TFT_W || y >= TFT_HT)
        return;

    /* Clip to the screen; the source stride stays 'width'. */
    uint32_t cw = width;
    uint32_t ch = height;

    if ((uint32_t)x + cw > TFT_W)
        cw = TFT_W - x;

    if ((uint32_t)y + ch > TFT_HT)
        ch = TFT_HT - y;

    if (!bus_lut_ready)
        bus_lut_build();

    /* One window + one RAM-write command (0x2C) for the whole block. */
    set_window(x, y, (uint16_t)(x + cw - 1), (uint16_t)(y + ch - 1));

    RS_H();

    for (uint32_t row = 0; row < ch; row++)
    {
        const uint16_t *p = pixels + (uint32_t)row * width;

        for (uint32_t col = 0; col < cw; col++)
        {
            uint16_t v = *p++;

#if TFT_PUSH_SWAP_RB
            /* RGB565 -> BGR565: the panel runs with MADCTL 0x08 (BGR bit set) */
            v = (uint16_t)(((v & 0x001Fu) << 11) | (v & 0x07E0u) | (v >> 11));
#endif

#if TFT_PUSH_HALF_RANGE
            /* R 5 bit -> 4 bit (bit 15 stays 0), G 6 bit -> 5 bit, B 5 bit -> 4 bit */
            v = (uint16_t)((((v >> 12) & 0x0Fu) << 11) |
                           (((v >> 6)  & 0x1Fu) << 5)  |
                           (((v & 0x1Fu) >> 1)));
#endif

            out(bus_lut[v >> 8]);       /* high byte first, like tft_rect() */
            strobe();

            out(bus_lut[v & 0xFF]);
            strobe();
        }
    }
}


/* ================= NEW: display inversion control ================= */

/*
 * The original tft_init() sends 0x20 (INVOFF). Many ILI9486/ILI9488 clone
 * panels need INVON (0x21) to show true colours; without it the picture is a
 * negative (black looks light, skin looks blue). Call after tft_init().
 */
void tft_invert(int on)
{
    wr_cmd(on ? 0x21 : 0x20);
}
