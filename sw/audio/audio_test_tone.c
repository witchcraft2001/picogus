/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 * PicoMEM DAC bring-up: no ISA, PSRAM, saved settings, USB or overclock.
 */
#include <stdint.h>
#ifndef PG_AUDIO_TEST_HOST
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "audio_i2s_minimal.h"

#if !defined(UG_BOARD_PICOMEM1) || !PG_AUDIO_TEST_TONE
#error "This diagnostic is for PicoMEM1 with PG_AUDIO_TEST_TONE enabled"
#endif
#endif

#define TONE_RATE 48000u
#define TONE_SECONDS 7u
/* Sine peak 8192 (-12 dBFS); approximately 0.525 Vrms at the unloaded DAC. */
static const int16_t sine[64] = {
    0, 803, 1598, 2378, 3135, 3862, 4551, 5197,
    5793, 6333, 6811, 7225, 7568, 7839, 8035, 8153,
    8192, 8153, 8035, 7839, 7568, 7225, 6811, 6333,
    5793, 5197, 4551, 3862, 3135, 2378, 1598, 803,
    0, -803, -1598, -2378, -3135, -3862, -4551, -5197,
    -5793, -6333, -6811, -7225, -7568, -7839, -8035, -8153,
    -8192, -8153, -8035, -7839, -7568, -7225, -6811, -6333,
    -5793, -5197, -4551, -3862, -3135, -2378, -1598, -803,
};

#ifndef PG_AUDIO_TEST_HOST
static void park_output(uint pin, bool value) {
    gpio_init(pin);
    gpio_put(pin, value);
    gpio_set_dir(pin, GPIO_OUT);
}
#endif

/* Exposed for the host test of this exact generator. */
uint32_t pg_audio_test_frame(uint32_t frame, uint32_t *phase) {
    unsigned second = frame / TONE_RATE;
    unsigned hz = second < 4 ? 100 : 1000;
    int16_t value = sine[*phase >> 26];
    *phase += (uint32_t)(((uint64_t)hz << 32) / TONE_RATE);
    int16_t left = 0, right = 0;
    if (second < 2) left = value;
    else if (second < 4) right = value;
    else if (second < 6) left = right = value;
    /* Legacy PIO FIFO: right high, left low (both I2S and FMT1 programs). */
    return ((uint32_t)(uint16_t)right << 16) | (uint16_t)left;
}

#ifndef PG_AUDIO_TEST_HOST
int main(void) {
    /* Do not touch the ISA data/mux outputs, CYW43 pins or PSRAM SPI pins.
     * Keep the card electrically idle; Sprinter need not access any port. */
    park_output(PM1_PIN_IRQ, true);
    park_output(PM1_PIN_SD_CS, true);
    park_output(PM1_PIN_IOCHRDY, false);
    park_output(PM1_PIN_AS, false);
    park_output(PM1_PIN_RD, true);
    /* SDK boot clock is normally 125 MHz. Make this diagnostic independent
     * of any future change to that default; never call overclock_370mhz(). */
    set_sys_clock_khz(125000, true);
    const audio_i2s_config_t config = {
        .data_pin = PM1_I2S_DATA,
        .clock_pin_base = PM1_I2S_BCK,
        .dma_channel = 6, /* unused: direct blocking PIO FIFO feed */
        .pio_sm = 3,
    };
    audio_i2s_minimal_setup(&config, TONE_RATE);
    uint32_t frame = 0, phase = 0;
    for (;;) {
        pio_sm_put_blocking(pio1, 3, pg_audio_test_frame(frame, &phase));
        if (++frame == TONE_SECONDS * TONE_RATE) frame = phase = 0;
    }
}
#endif
