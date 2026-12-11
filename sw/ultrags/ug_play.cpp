/* SPDX-License-Identifier: GPL-2.0-or-later
 * This program is free software under GPL version 2 or any later version.
 */
#include "ug_config.h"
#include "ug_minimal.h"
#include "ug_audio.h"
#include "ug_psram.h"
#include "ug_storage.h"
#include "ug_render.h"
#include "ug_s4.h"
#include "ug_memory.h"
#include "../common/picogus.h"
#include "include/pg_debug.h"
#include "ug_hwmap.h"
#include "pico/rand.h"
#include "hardware/clocks.h"
#include "hardware/irq.h"
#ifdef UG_PICOW_NE2000
#include "ne2000/ug_picow_net.h"
#endif
#if defined(UG_ISA_EARLY_READ) || defined(UG_ISA_COMPAT_READ)
#include "ug_handshake.h"
#elif defined(UG_ISA_PM)
#include "ug_pm.h"
#endif
extern void ug_board_maintenance(void);
static ug_psram_t ps;
static float spi_divider;
static bool audio_up;
static int16_t samples[UG_AUDIO_FRAMES*2];
static uint32_t serviced_at;
static void ug_refill_audio(void) {
    if(!audio_up) return;
    int idx=ug_audio_buf_get();
    if(idx<0) return;
    bool playing=ug_storage_render(samples,UG_AUDIO_FRAMES);
    uint32_t *dst=ug_audio_buf_ptr(idx);
    for(unsigned i=0;i<UG_AUDIO_FRAMES;i++) dst[i]=ug_audio_pack_frame(samples[2*i],samples[2*i+1]);
    ug_audio_buf_push(idx);
    if(playing) ug_audio_set_active(true); else ug_audio_finish();
}
static void service_commands(uint32_t now) {
    uint32_t gap=now-serviced_at;
    if(gap>ug_service_max_us) ug_service_max_us=gap;
    serviced_at=now;
    ug_minimal_dispatch();
}
#ifdef UG_PICOW_NE2000
/* Long CYW43 operations yield here on core1. Give framed and GS commands
 * time without re-entering radio or flash code. */
void ug_picow_audio_poll(void) {
    ug_refill_audio();
    uint32_t now=time_us_32();
    if(now-serviced_at>=32 && !ug_config_busy(&ug_cfg) && ug_minimal_work_pending())
        service_commands(now);
}
#endif
void ug_save_prepare(void) {
    if(!audio_up) return;
    ug_audio_suspend_idle();
    pio_sm_set_enabled(pio1,UG_I2S_SM,false);
    pio_sm_clear_fifos(pio1,UG_I2S_SM);
    pio_sm_set_pins_with_mask(pio1,UG_I2S_SM,0,1u<<UG_I2S_DATA_PIN);
}
void ug_save_restore(void) {
    if(!audio_up) return;
    uint32_t div=clock_get_hz(clk_sys)*4u/UG_AUDIO_RATE;
    pio_sm_set_clkdiv_int_frac(pio1,UG_I2S_SM,div>>8,div&255);
    pio_sm_set_clkdiv(pio1,UG_PSRAM_SM,spi_divider);
    pio_sm_set_enabled(pio1,UG_I2S_SM,true);
    ug_audio_resume_idle();
}
/* Kept in SRAM for debugger/diagnostic evidence even in printf-free builds. */
struct ug_psram_attempt { uint32_t divider256, sck_hz, tested, first_bad; uint8_t fudge, status; };
volatile ug_psram_attempt ug_psram_attempts[2];
volatile unsigned ug_psram_attempt_count;
extern board_type_t BOARD_TYPE;
void play_ultrags(void) {
#if defined(UG_ISA_EARLY_READ) || defined(UG_ISA_COMPAT_READ) || defined(UG_ISA_PM)
    ug_handshake_guard_core1();
#endif
    ug_hw_claim_audio(); ug_hw_claim_psram_sm();
    spi_divider=(float)clock_get_hz(clk_sys)/(UG_PSRAM_SCK_MHZ*2000000.0f);
    uint8_t audio_error=0;
    if(ug_audio_init(pio1,UG_I2S_SM,UG_DMA_I2S0,UG_DMA_I2S1,UG_I2S_DATA_PIN,UG_I2S_BCK_PIN,UG_AUDIO_RATE)) audio_error=3;
    else { audio_up=true; ug_audio_start(); }
    ug_storage_bind(&ps,get_rand_64());
    ug_memory_job_t startup={};
    bool fudge=BOARD_TYPE!=PICOGUS_2, initialized=false, published=false;
    unsigned attempt=0;
    serviced_at=time_us_32();
    for(;;) {
        if(audio_up) { ug_audio_stats audio; ug_audio_stats_copy(&audio); ug_storage_audio(audio.frames_out,audio.underruns); }
        /* Refill audio before any cooperative storage/CRC/parser slice. */
        ug_refill_audio();
        ug_maintenance_poll(); ug_board_maintenance(); service_commands(time_us_32());
        if(!published) {
            if(!initialized) {
                initialized=true;
                int failed=ug_psram_init(&ps,pio1,UG_PSRAM_SM,spi_divider,8u<<20,fudge);
                if(!failed) failed=ug_hw_psram_dma_check(ps.dma_tx,ps.dma_rx,ps.dma_async);
                if(failed) { startup={}; startup.status=17; startup.first_bad=UINT32_MAX; }
                else ug_memory_start(&startup,&ps,true,0,time_us_32());
            } else if(startup.active) ug_memory_step(&startup,time_us_32());
            else {
                ug_psram_attempt value={ps.divider256,
                    (ps.divider256?(uint32_t)((uint64_t)clock_get_hz(clk_sys)*128/ps.divider256):0),
                    startup.tested,startup.first_bad,(uint8_t)fudge,startup.status};
                /* Field copies avoid volatile aggregate assignment. */
                ug_psram_attempts[attempt].divider256=value.divider256;
                ug_psram_attempts[attempt].sck_hz=value.sck_hz;
                ug_psram_attempts[attempt].tested=value.tested;
                ug_psram_attempts[attempt].first_bad=value.first_bad;
                ug_psram_attempts[attempt].fudge=value.fudge;
                ug_psram_attempts[attempt].status=value.status;
                ug_psram_attempt_count=attempt+1;
                DBG_PRINTF("PSRAM attempt=%u fudge=%u div256=%lu sck=%lu status=%u tested=%lu first_bad=%08lx\n",
                    attempt,(unsigned)fudge,(unsigned long)ps.divider256,
                    (unsigned long)ug_psram_attempts[attempt].sck_hz,startup.status,
                    (unsigned long)startup.tested,(unsigned long)startup.first_bad);
                if(startup.status && !attempt) {
                    ug_psram_uninit(&ps);
                    if(!pio_sm_is_claimed(pio1,UG_PSRAM_SM)) ug_hw_claim_psram_sm();
                    attempt++; fudge=!fudge; initialized=false;
                } else {
                    ug_storage_publish(startup.status?0:startup.physical,startup.status,audio_error);
                    published=true;
                    if(!startup.status) hard_assert(!ug_hw_audit(BOARD_TYPE==PICOGUS_2));
                }
            }
        }
#ifdef UG_PICOW_NE2000
        if(published && !ug_config_busy(&ug_cfg)) ug_picow_radio_poll();
#endif
        tight_loop_contents();
    }
}
