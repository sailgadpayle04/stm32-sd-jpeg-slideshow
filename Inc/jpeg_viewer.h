/*
 * jpeg_viewer.h - root-directory JPEG scanner and fit-screen JPEG renderer
 * (FatFs R0.16 + TJpgDec R0.03, RGB565 output through tft_push_pixels()).
 */
#ifndef JPEG_VIEWER_H
#define JPEG_VIEWER_H

#include <stdint.h>
#include "main.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JV_MAX_FILES   128u   /* max. JPEG files remembered (8.3 names, 13 bytes each) */
#define JV_NAME_LEN    13u

/* Result of the fit-screen computation for one image. */
typedef struct {
    uint8_t  scale;   /* TJpgDec hardware scale: image is decoded at 1/(1<<scale)   */
    uint16_t sw, sh;  /* decoded (scaled) size = ceil(w / 2^scale), ceil(h / 2^scale) */
    uint16_t dw, dh;  /* size shown on the TFT (aspect ratio preserved, <= 320 x 480) */
    uint16_t x0, y0;  /* top-left corner on the TFT (image centred)                  */
} jv_fit_t;

/* Pure function (no hardware access): fit w x h into 320 x 480, never enlarge. */
void jv_compute_fit(uint16_t w, uint16_t h, jv_fit_t *fit);

/* Scan the root directory of the mounted volume. APP_OK, APP_ERR_EMPTY_CARD,
 * APP_ERR_NO_JPEG or APP_ERR_FILE_READ. */
app_err_t jv_scan(void);

uint16_t    jv_count(void);
const char *jv_name(uint16_t index);

/* Open, decode and display image 'index' (fit screen, centred, black borders). */
app_err_t jv_show(uint16_t index);

/* Details of the last jv_scan()/jv_show() failure, for the error screen. */
uint8_t jv_last_fresult(void);    /* FatFs FRESULT  */
uint8_t jv_last_jresult(void);    /* TJpgDec JRESULT */

#ifdef __cplusplus
}
#endif

#endif /* JPEG_VIEWER_H */
