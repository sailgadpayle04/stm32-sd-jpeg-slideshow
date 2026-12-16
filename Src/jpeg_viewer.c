/*
 * jpeg_viewer.c - JPEG file scanner and fit-screen renderer
 *
 * FatFs R0.16 (read-only), TJpgDec R0.03 (JD_FORMAT = 1 -> RGB565).
 *
 * Fit-screen strategy
 * -------------------
 * TJpgDec can only down-scale by 1/1, 1/2, 1/4, 1/8 (jd_decomp 'scale' 0..3).
 * 1. The target size (dw x dh) keeps the aspect ratio and fits 320 x 480;
 *    images that already fit are shown 1:1 (never enlarged).
 * 2. The decoder is asked for the largest hardware reduction that still gives
 *    at least the target size (cheap, done inside the IDCT).
 * 3. If the result is bigger than the target (e.g. 800x600 -> 400x300 for a
 *    320x240 target) the output callback drops pixels with a nearest-neighbour
 *    mapping, so the aspect ratio is kept exactly (no stretching).
 *    When the hardware size equals the target, blocks go straight to the TFT.
 * No frame buffer is used: every MCU block is converted and pushed on arrival.
 */

#include <string.h>
#include "ff.h"
#include "tjpgd.h"
#include "tft.h"
#include "main.h"
#include "jpeg_viewer.h"

#if JD_FORMAT != 1
#error "tjpgdcnf.h: JD_FORMAT must be 1 (RGB565)"
#endif
#if JD_USE_SCALE == 0
#error "tjpgdcnf.h: JD_USE_SCALE must be 1"
#endif

#define JV_POOL_SIZE    4096u   /* TJpgDec work area (3100 B documented for the default config) */
#define JV_BLK_PIXELS   256u    /* largest MCU block (16 x 16) after scaling */

/* ---------------- static memory ---------------- */

static char     s_names[JV_MAX_FILES][JV_NAME_LEN];
static uint16_t s_count;

static FIL      s_fil;
static JDEC     s_jd;
static uint8_t  s_pool[JV_POOL_SIZE] __attribute__((aligned(4)));

static uint16_t s_xmap[TFT_W];      /* dest column -> source column */
static uint16_t s_ymap[TFT_HT];     /* dest row    -> source row    */
static uint16_t s_blk[JV_BLK_PIXELS];

static uint8_t  s_last_fr;
static uint8_t  s_last_jr;

typedef struct {
    FIL      *fil;
    FRESULT   fr;        /* last FatFs result of the input callback */
    uint16_t  x0, y0;    /* image origin on the TFT                 */
    uint16_t  dw, dh;    /* displayed size                          */
    uint8_t   direct;    /* 1: decoded size == displayed size       */
} jv_ctx_t;

static jv_ctx_t s_ctx;

/* ---------------- accessors ---------------- */

uint16_t jv_count(void) { return s_count; }

const char *jv_name(uint16_t index)
{
    return (index < s_count) ? s_names[index] : "";
}

uint8_t jv_last_fresult(void) { return s_last_fr; }
uint8_t jv_last_jresult(void) { return s_last_jr; }

/* ---------------- directory scan ---------------- */

static char up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int is_jpeg_name(const char *name)
{
    const char *dot = 0;

    for (const char *p = name; *p; p++)
        if (*p == '.')
            dot = p;

    if (!dot)
        return 0;

    char e[5] = {0, 0, 0, 0, 0};
    uint32_t i;

    for (i = 0; i < 4u && dot[1u + i]; i++)
        e[i] = up(dot[1u + i]);

    if (dot[1u + i])                    /* extension longer than 4 chars */
        return 0;

    /* With FF_USE_LFN = 0 a long name such as photo.jpeg is listed under its
     * 8.3 alias (PHOTO.JPE), hence JPE is accepted as well. */
    return !strcmp(e, "JPG") || !strcmp(e, "JPE") || !strcmp(e, "JPEG");
}

app_err_t jv_scan(void)
{
    DIR      dir;
    FILINFO  fno;
    FRESULT  fr;
    uint32_t entries = 0;

    s_count   = 0;
    s_last_fr = FR_OK;
    s_last_jr = JDR_OK;

    fr = f_opendir(&dir, "/");
    if (fr != FR_OK)
    {
        s_last_fr = (uint8_t)fr;
        return APP_ERR_FILE_READ;
    }

    for (;;)
    {
        fr = f_readdir(&dir, &fno);
        if (fr != FR_OK)
        {
            s_last_fr = (uint8_t)fr;
            f_closedir(&dir);
            return APP_ERR_FILE_READ;
        }

        if (fno.fname[0] == 0)          /* end of directory */
            break;

        entries++;

        if (fno.fattrib & (AM_DIR | AM_HID | AM_SYS))
            continue;

#if FF_USE_LFN
        const char *nm = fno.altname[0] ? fno.altname : fno.fname;
#else
        const char *nm = fno.fname;
#endif

        if (!is_jpeg_name(nm) || s_count >= JV_MAX_FILES)
            continue;

        uint32_t i;
        for (i = 0; i < JV_NAME_LEN - 1u && nm[i]; i++)
            s_names[s_count][i] = nm[i];
        s_names[s_count][i] = 0;
        s_count++;
    }

    f_closedir(&dir);

    if (entries == 0)
        return APP_ERR_EMPTY_CARD;
    if (s_count == 0)
        return APP_ERR_NO_JPEG;

    return APP_OK;
}

/* ---------------- fit-screen computation ---------------- */

static uint16_t ceil_shift(uint16_t v, uint8_t s)
{
    return (uint16_t)(((uint32_t)v + (1u << s) - 1u) >> s);
}

void jv_compute_fit(uint16_t w, uint16_t h, jv_fit_t *f)
{
    uint32_t dw, dh;
    uint8_t  s = 0;

    if (w <= TFT_W && h <= TFT_HT)
    {
        dw = w;                                     /* fits: no scaling, no enlarging */
        dh = h;
    }
    else if ((uint32_t)w * TFT_HT >= (uint32_t)h * TFT_W)
    {
        dw = TFT_W;                                 /* width limited */
        dh = ((uint32_t)h * TFT_W + w / 2u) / w;
    }
    else
    {
        dh = TFT_HT;                                /* height limited */
        dw = ((uint32_t)w * TFT_HT + h / 2u) / h;
    }

    if (dw < 1u) dw = 1u;
    if (dh < 1u) dh = 1u;
    if (dw > TFT_W)  dw = TFT_W;
    if (dh > TFT_HT) dh = TFT_HT;

    /* Largest hardware reduction that still yields >= target size */
    while (s < 3u &&
           ceil_shift(w, (uint8_t)(s + 1u)) >= dw &&
           ceil_shift(h, (uint8_t)(s + 1u)) >= dh)
        s++;

    f->scale = s;
    f->sw    = ceil_shift(w, s);
    f->sh    = ceil_shift(h, s);
    f->dw    = (uint16_t)dw;
    f->dh    = (uint16_t)dh;
    f->x0    = (uint16_t)((TFT_W  - dw) / 2u);
    f->y0    = (uint16_t)((TFT_HT - dh) / 2u);
}

/* map[d] = source index for destination index d (centre sampling).
 * Requires sn >= dn, which makes map[] strictly increasing and < sn. */
static void build_map(uint16_t *map, uint16_t dn, uint16_t sn)
{
    for (uint32_t d = 0; d < dn; d++)
        map[d] = (uint16_t)(((2u * d + 1u) * sn) / (2u * dn));
}

/* first index i in tab[0..n) with tab[i] >= v (n if none) */
static uint32_t lower_bound(const uint16_t *tab, uint32_t n, uint32_t v)
{
    uint32_t lo = 0, hi = n;

    while (lo < hi)
    {
        uint32_t mid = (lo + hi) >> 1;
        if (tab[mid] < v) lo = mid + 1u;
        else              hi = mid;
    }
    return lo;
}

/* ---------------- TJpgDec callbacks ---------------- */

/* Input: buff != NULL -> read; buff == NULL -> skip 'nbyte' bytes.
 * Returns the number of bytes read/skipped, 0 on error. */
static size_t jv_in(JDEC *jd, uint8_t *buff, size_t nbyte)
{
    jv_ctx_t *c = (jv_ctx_t *)jd->device;

    if (buff)
    {
        UINT br = 0;

        c->fr = f_read(c->fil, buff, (UINT)nbyte, &br);
        if (c->fr != FR_OK)
            return 0;

        return br;                      /* br < nbyte at end of file */
    }
    else
    {
        FSIZE_t target = f_tell(c->fil) + nbyte;

        c->fr = f_lseek(c->fil, target);
        if (c->fr != FR_OK || f_tell(c->fil) != target)
            return 0;

        return nbyte;
    }
}

/* Output: one MCU block of RGB565 pixels. Return 1 to continue, 0 to abort. */
static int jv_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    jv_ctx_t       *c   = (jv_ctx_t *)jd->device;
    const uint16_t *src = (const uint16_t *)bitmap;

    if (rect->right < rect->left || rect->bottom < rect->top)
        return 0;

    uint32_t bw = (uint32_t)rect->right  - rect->left + 1u;
    uint32_t bh = (uint32_t)rect->bottom - rect->top  + 1u;

    if (c->direct)
    {
        tft_push_pixels((uint16_t)(c->x0 + rect->left),
                        (uint16_t)(c->y0 + rect->top),
                        (uint16_t)bw, (uint16_t)bh, src);
        return 1;
    }

    /* Destination columns/rows whose source pixel lies inside this block */
    uint32_t dx0 = lower_bound(s_xmap, c->dw, rect->left);
    uint32_t dx1 = lower_bound(s_xmap, c->dw, (uint32_t)rect->right + 1u);
    uint32_t dy0 = lower_bound(s_ymap, c->dh, rect->top);
    uint32_t dy1 = lower_bound(s_ymap, c->dh, (uint32_t)rect->bottom + 1u);

    if (dx1 <= dx0 || dy1 <= dy0)
        return 1;                       /* block contributes no pixel */

    uint32_t ow = dx1 - dx0;
    uint32_t oh = dy1 - dy0;

    if (ow * oh > JV_BLK_PIXELS)
        return 0;                       /* cannot happen for baseline MCUs; never overflow */

    uint16_t *o = s_blk;

    for (uint32_t j = 0; j < oh; j++)
    {
        const uint16_t *row = src + (uint32_t)(s_ymap[dy0 + j] - rect->top) * bw;

        for (uint32_t i = 0; i < ow; i++)
            *o++ = row[s_xmap[dx0 + i] - rect->left];
    }

    tft_push_pixels((uint16_t)(c->x0 + dx0), (uint16_t)(c->y0 + dy0),
                    (uint16_t)ow, (uint16_t)oh, s_blk);
    return 1;
}

/* ---------------- display ---------------- */

static void clear_borders(const jv_fit_t *f)
{
    uint16_t bottom = (uint16_t)(f->y0 + f->dh);
    uint16_t right  = (uint16_t)(f->x0 + f->dw);

    if (f->y0)
        tft_rect(0, 0, TFT_W, f->y0, BLACK);
    if (bottom < TFT_HT)
        tft_rect(0, bottom, TFT_W, (uint16_t)(TFT_HT - bottom), BLACK);
    if (f->x0)
        tft_rect(0, f->y0, f->x0, f->dh, BLACK);
    if (right < TFT_W)
        tft_rect(right, f->y0, (uint16_t)(TFT_W - right), f->dh, BLACK);
}

app_err_t jv_show(uint16_t index)
{
    char      path[2u + JV_NAME_LEN];
    jv_fit_t  fit;
    FRESULT   fr;
    JRESULT   jr;
    app_err_t err = APP_OK;
    uint32_t  i;

    s_last_fr = FR_OK;
    s_last_jr = JDR_OK;

    if (index >= s_count)
        return APP_ERR_NO_JPEG;

    path[0] = '/';
    for (i = 0; s_names[index][i] && i < JV_NAME_LEN - 1u; i++)
        path[1u + i] = s_names[index][i];
    path[1u + i] = 0;

    fr = f_open(&s_fil, path, FA_READ);
    if (fr != FR_OK)
    {
        s_last_fr = (uint8_t)fr;
        return APP_ERR_FILE_OPEN;
    }

    s_ctx.fil = &s_fil;
    s_ctx.fr  = FR_OK;

    /* ---- header ---- */
    jr = jd_prepare(&s_jd, jv_in, s_pool, sizeof(s_pool), &s_ctx);
    s_last_jr = (uint8_t)jr;
    s_last_fr = (uint8_t)s_ctx.fr;

    if (jr != JDR_OK)
    {
        f_close(&s_fil);

        if (s_ctx.fr != FR_OK)                  return APP_ERR_FILE_READ;
        if (jr == JDR_FMT2 || jr == JDR_FMT3)   return APP_ERR_JPEG_UNSUPPORTED;
        if (jr == JDR_MEM1 || jr == JDR_MEM2)   return APP_ERR_JPEG_MEMORY;
        return APP_ERR_JPEG_HEADER;             /* JDR_INP, JDR_FMT1, JDR_PAR, ... */
    }

    if (s_jd.width == 0 || s_jd.height == 0)
    {
        f_close(&s_fil);
        return APP_ERR_JPEG_HEADER;
    }

    /* ---- geometry ---- */
    jv_compute_fit(s_jd.width, s_jd.height, &fit);

    s_ctx.x0     = fit.x0;
    s_ctx.y0     = fit.y0;
    s_ctx.dw     = fit.dw;
    s_ctx.dh     = fit.dh;
    s_ctx.direct = (fit.sw == fit.dw && fit.sh == fit.dh);

    if (!s_ctx.direct)
    {
        build_map(s_xmap, fit.dw, fit.sw);
        build_map(s_ymap, fit.dh, fit.sh);
    }

    clear_borders(&fit);

    /* ---- decode + draw ---- */
    jr = jd_decomp(&s_jd, jv_out, fit.scale);
    s_last_jr = (uint8_t)jr;
    s_last_fr = (uint8_t)s_ctx.fr;

    if (jr != JDR_OK)
    {
        if (s_ctx.fr != FR_OK)  err = APP_ERR_FILE_READ;
        else                    err = APP_ERR_JPEG_DECODE;   /* JDR_INP: truncated data, JDR_FMT1: corrupt, JDR_INTR: aborted */
    }

    f_close(&s_fil);
    return err;
}
