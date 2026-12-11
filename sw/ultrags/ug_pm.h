/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 *
 * PicoMEM 1.x ISA front end glue (see isa/pm_isa.pio): every captured
 * cycle is held with IOCHRDY by the PIO and answered by core 0, so the
 * independent core-1 fuse below only has to watch the IOCHRDY pad.
 * The three guard entry points keep the names the handshake transports use
 * so shared callers need one extra #if, not a second code path.
 */
#ifndef UG_PM_H
#define UG_PM_H
#include <stdbool.h>
#include <stdint.h>
#include "hardware/pio.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Core 0: add programs to pio0, claim SM0 (IOW) / SM1 (IOR), set up pads.
 * Does not enable the state machines: call ug_pm_isa_enable() after the
 * core-1 fuse reports ready. Returns the two program offsets. */
void ug_pm_isa_init(float clkdiv, unsigned *iow_offset, unsigned *ior_offset);
void ug_pm_isa_enable(void);

/* Core 1, first thing in play_ultrags/play_gus/play_adlib (before any alarm
 * pool is created, so hardware alarm 2 is still free): arm the fuse. */
void ug_handshake_guard_core1(void);
bool ug_handshake_guard_ready(void);
bool ug_handshake_failed(void);        /* fuse tripped: bus released for good */

/* Serviced verdicts, read by the fuse as progress. Core 0 is the only
 * writer: a plain load + release store (no M0+ atomic-RMW spinlock on every
 * bus cycle); the fuse only compares successive values. */
extern unsigned ug_pm_completions;
static inline void ug_pm_note_completion(void) {
    __atomic_store_n(&ug_pm_completions,
                     __atomic_load_n(&ug_pm_completions, __ATOMIC_RELAXED) + 1u,
                     __ATOMIC_RELEASE);
}
#if !PICO_NO_HARDWARE
/* IOW: 0 releases, UINT32_MAX holds for the slow part; IOR: 0 ends the
 * cycle, UINT32_MAX announces the value word, 0xFF00|byte supplies it. */
static inline void ug_pm_put(PIO pio, unsigned sm, uint32_t word) {
    pio_sm_put(pio, sm, word);
    if (word != UINT32_MAX) ug_pm_note_completion();
}
#endif
#ifdef __cplusplus
}
#endif
#endif
