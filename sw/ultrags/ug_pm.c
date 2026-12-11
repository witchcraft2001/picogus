/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 * PicoMEM 1.x ISA front end: PIO setup and the core-1 IOCHRDY fuse.
 */
#include "ug_pm.h"
#include "ug_led_diag.h"
#ifdef SOUND_ULTRAGS
#include "ug_hwmap.h"
#endif
#include "hardware/pio.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/timer.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include "pm_isa.pio.h"

/* The .define values in pm_isa.pio must match the board header. */
_Static_assert(PM_AD0_PIN == PM1_PIN_AD0 && PM_IOR_PIN == PM1_PIN_IOR &&
               PM_IOW_PIN == PM1_PIN_IOW && PM_RD_PIN == PM1_PIN_RD &&
               PM_AS_PIN == PM1_PIN_AS && PM_IOCHRDY_PIN == PM1_PIN_IOCHRDY,
               "pm_isa.pio pins differ from boards/picomem1.h");
_Static_assert(sizeof(pm_iow_program_instructions) + sizeof(pm_ior_program_instructions) <= 64,
               "PicoMEM ISA front end must fit the 32-word pio0");

enum { GUARD_PERIOD_US = 100, GUARD_HOLD_US = 10000 };
unsigned ug_pm_completions;
static bool ready, failed, tracking;
static uint32_t held_since;

bool ug_handshake_guard_ready(void) { return __atomic_load_n(&ready, __ATOMIC_ACQUIRE); }
bool ug_handshake_failed(void) { return __atomic_load_n(&failed, __ATOMIC_ACQUIRE); }

void ug_pm_isa_init(float clkdiv, unsigned *iow_offset, unsigned *ior_offset) {
    hard_assert(pio_can_add_program(pio0, &pm_iow_program));
    *iow_offset = pio_add_program(pio0, &pm_iow_program);
    hard_assert(pio_can_add_program(pio0, &pm_ior_program));
    *ior_offset = pio_add_program(pio0, &pm_ior_program);
    pio_sm_claim(pio0, 0);
    pio_sm_claim(pio0, 1);
    pm_isa_pins_init(pio0);
    pm_iow_program_init(pio0, 0, *iow_offset, clkdiv);
    pm_ior_program_init(pio0, 1, *ior_offset, clkdiv);
#ifdef SOUND_ULTRAGS
    ug_hw_note_program(pio0, *iow_offset, pm_iow_program.length, "pm-iow");
    ug_hw_note_program(pio0, *ior_offset, pm_ior_program.length, "pm-ior");
#endif
}

void ug_pm_isa_enable(void) {
    /* Both SMs start at their restart label, which releases WAIT and puts
     * the mux in the idle phase before the first strobe is looked at. */
    pio_set_sm_mask_enabled(pio0, 3u, true);
}

/* Permanent release: disconnect both SMs from the bus and park every pad
 * the ISA front end owns in its idle state (IOCHRDY off, address phase,
 * data pins inputs). A tripped fuse is only cleared by a card reset. */
static void release_bus(unsigned reason) {
    ug_led_diag_fault(reason);
    __atomic_store_n(&failed, true, __ATOMIC_RELEASE);
    pio_set_sm_mask_enabled(pio0, 3u, false);
    for (unsigned pin = PM_AD0_PIN; pin < PM_AD0_PIN + 8; pin++) {
        gpio_set_dir(pin, GPIO_IN);
        gpio_set_function(pin, GPIO_FUNC_SIO);
    }
    static const struct { uint8_t pin, level; } idle[] = {
        { PM_IOCHRDY_PIN, 0 }, { PM_AS_PIN, 0 }, { PM_RD_PIN, 1 } };
    for (unsigned i = 0; i < 3; i++) {   /* SIO latch first, then the function */
        gpio_put(idle[i].pin, idle[i].level);
        gpio_set_dir(idle[i].pin, GPIO_OUT);
        gpio_set_function(idle[i].pin, GPIO_FUNC_SIO);
    }
}

static void guard_irq(void) {
    static unsigned observed;
    timer_hw->intr = 1u << 2;
    uint32_t now = time_us_32();
    timer_hw->alarm[2] = now + GUARD_PERIOD_US;
    ug_led_diag_guard_beat();
    if (ug_handshake_failed()) return;
    unsigned completed = __atomic_load_n(&ug_pm_completions, __ATOMIC_ACQUIRE);
    if (completed != observed) { observed = completed; tracking = false; }
    bool holding = (pio0->dbg_padout & (1u << PM_IOCHRDY_PIN)) != 0;
    if (!holding) tracking = false;
    else if (!tracking) { held_since = now; tracking = true; }
    else if ((uint32_t)(now - held_since) >= GUARD_HOLD_US)
        release_bus(UG_LED_HOLD_TIMEOUT);
}

void ug_handshake_guard_core1(void) {
    hardware_alarm_claim(2);
    irq_set_exclusive_handler(TIMER_IRQ_2, guard_irq);
    irq_set_priority(TIMER_IRQ_2, 0);
    timer_hw->intr = 1u << 2;
    timer_hw->alarm[2] = time_us_32() + GUARD_PERIOD_US;
    hw_set_bits(&timer_hw->inte, 1u << 2);
    irq_set_enabled(TIMER_IRQ_2, true);
    __atomic_store_n(&ready, true, __ATOMIC_RELEASE);
}
