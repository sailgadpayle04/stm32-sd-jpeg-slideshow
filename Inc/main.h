/*
 * main.h - platform definitions and application-wide declarations
 *
 * STM32 NUCLEO-F446RE, bare metal (no HAL, no stm32f4xx.h needed).
 * The register definitions below are the ones from the original LCD test
 * program, extended only by members that come AFTER BSRR (LCKR/AFRL/AFRH)
 * plus the SPI1 / RCC_APB2ENR registers needed by the SD card driver.
 * Do not include stm32f4xx.h in the same translation unit (name clashes).
 */
#ifndef MAIN_H
#define MAIN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ================= CLOCKS ================= */

/* Set by SystemInit(): HSI 16 MHz -> PLL. 128 MHz keeps the SD clock at exactly
 * 4 MHz (APB2 / 16) and needs no over-drive. */
#define SYSCLK_HZ   128000000u
#define APB2_HZ     (SYSCLK_HZ / 2u)

/* ================= REGISTER DEFINITIONS ================= */

typedef struct {
    volatile uint32_t MODER;
    volatile uint32_t OTYPER;
    volatile uint32_t OSPEEDR;
    volatile uint32_t PUPDR;
    volatile uint32_t IDR;
    volatile uint32_t ODR;
    volatile uint32_t BSRR;
    volatile uint32_t LCKR;     /* added (after BSRR: original offsets unchanged) */
    volatile uint32_t AFRL;     /* added */
    volatile uint32_t AFRH;     /* added */
} GPIO_t;

#define GPIOA ((GPIO_t *)0x40020000u)
#define GPIOB ((GPIO_t *)0x40020400u)
#define GPIOC ((GPIO_t *)0x40020800u)

typedef struct {
    volatile uint32_t CR1;
    volatile uint32_t CR2;
    volatile uint32_t SR;
    volatile uint32_t DR;
    volatile uint32_t CRCPR;
    volatile uint32_t RXCRCR;
    volatile uint32_t TXCRCR;
    volatile uint32_t I2SCFGR;
    volatile uint32_t I2SPR;
} SPI_t;

#define SPI1 ((SPI_t *)0x40013000u)

#define RCC_CR      (*(volatile uint32_t *)0x40023800u)
#define RCC_PLLCFGR (*(volatile uint32_t *)0x40023804u)
#define RCC_CFGR    (*(volatile uint32_t *)0x40023808u)
#define FLASH_ACR   (*(volatile uint32_t *)0x40023C00u)

#define RCC_AHB1ENR (*(volatile uint32_t *)0x40023830u)
#define RCC_APB2ENR (*(volatile uint32_t *)0x40023844u)

#define SYST_CSR (*(volatile uint32_t *)0xE000E010u)
#define SYST_RVR (*(volatile uint32_t *)0xE000E014u)
#define SYST_CVR (*(volatile uint32_t *)0xE000E018u)


/* ================= TIMING (implemented in main.c) ================= */

/* Blocking delay (SysTick polling). */
void delay_ms(uint32_t ms);

/*
 * Polled millisecond counter (SysTick COUNTFLAG accumulated on every call).
 * Use it for time-outs: t0 = millis(); ... while ((millis() - t0) < limit).
 * It must be polled more often than once per millisecond (a missed poll only
 * lengthens a time-out, it never shortens it).  Several time-outs can be
 * nested because they all read the same counter.
 */
uint32_t millis(void);

/* ================= APPLICATION ERROR CODES ================= */

typedef enum {
    APP_OK                   = 0,
    APP_ERR_SD_NO_CARD       = 1,   /* no response at all from the card     */
    APP_ERR_SD_INIT          = 2,   /* SD initialisation failure            */
    APP_ERR_SD_TIMEOUT       = 3,   /* SD timeout (ACMD41 / busy)           */
    APP_ERR_FAT_MOUNT        = 4,   /* FAT mount failure                    */
    APP_ERR_EMPTY_CARD       = 5,   /* root directory has no entries        */
    APP_ERR_NO_JPEG          = 6,   /* no JPEG images found                 */
    APP_ERR_FILE_OPEN        = 7,   /* f_open failed                        */
    APP_ERR_FILE_READ        = 8,   /* f_read / f_lseek / disk read failed  */
    APP_ERR_JPEG_HEADER      = 9,   /* JPEG header error                    */
    APP_ERR_JPEG_DECODE      = 10,  /* JPEG decoding error                  */
    APP_ERR_JPEG_UNSUPPORTED = 11,  /* unsupported JPEG (e.g. progressive)  */
    APP_ERR_JPEG_MEMORY      = 12   /* TJpgDec work pool too small          */
} app_err_t;

const char *app_err_text(app_err_t e);

/* Implemented in diskio.c: forget the "initialised" state so that the next
 * f_mount() calls disk_initialize() again (card re-insertion / retry). */
void disk_invalidate(void);

#ifdef __cplusplus
}
#endif

#endif /* MAIN_H */
