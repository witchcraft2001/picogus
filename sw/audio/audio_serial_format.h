/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 * One compile-time selection shared by legacy and UltraGS audio paths.
 */
#pragma once

#if PG_AUDIO_FMT1
#if PICO_AUDIO_I2S_CLOCK_PINS_SWAPPED
#error "PG_AUDIO_FMT1 requires BCK at clock_pin_base and LRCK at base+1"
#endif
#include "audio_left_justified.pio.h"
#define PG_AUDIO_PROGRAM audio_left_justified_program
#define PG_AUDIO_PROGRAM_INIT audio_left_justified_program_init
#define PG_AUDIO_PROGRAM_NAME "audio_lj"
#else
#include "audio_i2s.pio.h"
#if PICO_AUDIO_I2S_CLOCK_PINS_SWAPPED
#define PG_AUDIO_PROGRAM audio_i2s_swapped_program
#else
#define PG_AUDIO_PROGRAM audio_i2s_program
#endif
#define PG_AUDIO_PROGRAM_INIT audio_i2s_program_init
#define PG_AUDIO_PROGRAM_NAME "audio_i2s"
#endif
