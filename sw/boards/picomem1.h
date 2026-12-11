/* SPDX-License-Identifier: GPL-2.0-or-later
 * Board config for the PicoMEM 1.x clone (schematic 2026-10-15) used as an
 * Ultra GS / GUS / AdLib card in a Sprinter ISA-8 slot.
 *
 * Pico W module (RP2040).  CYW43 owns GP23/24/25/29: the radio is never
 * linked, and nothing in this firmware may touch those pins.
 *
 * ISA bus: three-phase multiplexer (74LVC257 x3 + 74CB3T3245), see
 * sw/isa/pm_isa.pio.  The pin numbers below are the only place they are
 * written down for C code; the PIO programs repeat them as .define.
 */
// pico_cmake_set PICO_PLATFORM        = rp2040
// pico_cmake_set PICO_CYW43_SUPPORTED = 1

#ifndef _BOARDS_PICOMEM1_H
#define _BOARDS_PICOMEM1_H

#define PICO_XOSC_STARTUP_DELAY_MULTIPLIER 64
#define PICO_FLASH_SPI_CLKDIV 4

/* ---- ISA bus (multiplexed) ------------------------------------------- */
#define PM1_PIN_IRQ     0   /* IRQ via 74LVC04 (push-pull): GP0=1 releases, GP0=0 asserts */
#define PM1_PIN_AEN     1   /* /AEN through U5: 1 = normal cycle, 0 = DMA cycle */
#define PM1_PIN_SD_CS   3   /* SD card CS, shares SPI with the PSRAM: keep HIGH */
#define PM1_PIN_AD0     8   /* GP8..GP15: A0..A7 / A8..A15 / D0..D7 by phase */
#define PM1_PIN_MR      16  /* phase AS=0: /MEMR, phase AS=1: A16 */
#define PM1_PIN_MW      17
#define PM1_PIN_IOR     18  /* phase AS=0: /IOR, phase AS=1: A18 */
#define PM1_PIN_IOW     19  /* phase AS=0: /IOW, phase AS=1: A19 */
#define PM1_PIN_RD      20  /* /R_D: 1 = address mux drives GP8..15, 0 = data buffer */
#define PM1_PIN_AS      21  /* 0 = A0..A7 + strobes, 1 = A8..A15 + A16..A19 */
#define PM1_PIN_IOCHRDY 22  /* inverted by U9, open drain: 1 = hold the cycle (WAIT) */

/* ---- PSRAM LY68L6400 (8 MiB) on the SPI bus shared with the SD card ---- */
#define PM1_PSRAM_MISO  4
#define PM1_PSRAM_CS    5
#define PM1_PSRAM_SCK   6   /* = CS+1: the PSRAM PIO drives CS and SCK as a pair */
#define PM1_PSRAM_MOSI  7

/* ---- PCM5102 I2S ------------------------------------------------------ */
#define PM1_I2S_DATA    26
#define PM1_I2S_BCK     27  /* LRCK = BCK+1 = GP28 (also the UART J6 pin) */
#define PM1_I2S_LRCK    28

/* ---- Debug -------------------------------------------------------------- */
/* No UART: RP2040 UART TX exists only on GP0/12/16/28 (UART0) and GP4/8/20/24
 * (UART1), all taken here (IRQ, bus, I2S LRCK, PSRAM). GP2 (J9, GP02#) has no
 * UART function. Debug output (PGDEBUG) is USB CDC only. */

#include "boards/pico_w.h"

/* pico_w.h defaults UART0 to GP0/GP1 = ISA IRQ and /AEN here. Remove the
 * default UART so neither stdio_uart nor ERR_PUTS ever claims those pins. */
#undef PICO_DEFAULT_UART
#undef PICO_DEFAULT_UART_TX_PIN
#undef PICO_DEFAULT_UART_RX_PIN
#endif
