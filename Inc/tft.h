/*
 * tft.h - ILI9486 8-bit parallel TFT driver (extracted from the original
 * working LCD test program, plus tft_push_pixels()).
 */
#ifndef TFT_H
#define TFT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ================= DISPLAY SETTINGS (unchanged) ================= */

#define TFT_W   320
#define TFT_HT  480

#define BLACK   0x0000
#define WHITE   0xFFFF
#define RED     0xF800
#define GREEN   0x07E0
#define BLUE    0x001F
#define YELLOW  0xFFE0
#define CYAN    0x07FF
#define MAGENTA 0xF81F

/*
 * 1 = tft_push_pixels() swaps red and blue. Default 0: the start-up colour
 * strips showed the image path needs NO swap (it must match tft_rect()).
 */
#ifndef TFT_PUSH_SWAP_RB
#define TFT_PUSH_SWAP_RB 0
#endif

/*
 * 1 = tft_push_pixels() halves all three channels (R 0-15, G 0-31, B 0-15) so
 * the red MSB (bus line D7 / bit 15) is never needed. Test/workaround for a
 * panel that loses D7: the image is darker but the hues become correct.
 */
#ifndef TFT_PUSH_HALF_RANGE
#define TFT_PUSH_HALF_RANGE 0
#endif

/*
 * 1 = send INVON (0x21) after tft_init(); 0 = INVOFF (0x20, the original behaviour).
 * Set it to the value that makes black look black on the start-up screen.
 */
#ifndef TFT_INVERT
#define TFT_INVERT 0
#endif

/* GPIO set-up of the LCD pins (was gpio_init() in the original program). */
void tft_gpio_init(void);

/* Original drawing API - code unchanged. */
void tft_init(void);
void tft_invert(int on);
void tft_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);
void tft_fill(uint16_t color);
void tft_pixel(uint16_t x, uint16_t y, uint16_t color);
void tft_hline(uint16_t x, uint16_t y, uint16_t w, uint16_t color);
void tft_vline(uint16_t x, uint16_t y, uint16_t h, uint16_t color);
void tft_outline(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);
void tft_line(int x0, int y0, int x1, int y1, uint16_t color);
void tft_char(uint16_t x, uint16_t y, char c, uint16_t color, uint16_t bg, uint8_t scale);
void tft_text(uint16_t x, uint16_t y, const char *str, uint16_t color, uint16_t bg, uint8_t scale);
void tft_number(uint16_t x, uint16_t y, int number, uint16_t color, uint16_t bg, uint8_t scale);

/*
 * Push a width x height block of RGB565 pixels (row-major, stride = width,
 * host-order uint16_t as produced by TJpgDec with JD_FORMAT = 1) to (x, y).
 *  - one address-window setup + one RAM-write command per call
 *  - uses the original 8-bit bus / WR strobe timing
 *  - the part of the block that lies right of / below the screen is clipped
 *    (x, y are unsigned, so nothing can lie left of / above it)
 */
void tft_push_pixels(uint16_t x, uint16_t y,
                     uint16_t width, uint16_t height,
                     const uint16_t *pixels);

#ifdef __cplusplus
}
#endif

#endif /* TFT_H */
