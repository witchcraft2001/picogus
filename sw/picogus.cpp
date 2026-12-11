/*
 *  Copyright (C) 2022-2024  Ian Scott
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */

#include <string.h>
#include "include/pg_debug.h"
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/adc.h"
#include "hardware/pio.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/regs/vreg_and_chip_reset.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"

#include "system/overclock.h"
#include "system/pico_reflash.h"
#include "system/flash_settings.h"

// For multifw
#include "hardware/watchdog.h"
#include "hardware/structs/watchdog.h"

#include "../common/picogus.h"
#ifdef SOUND_ULTRAGS
#include "ultrags/ug_opl.h"
#include "ultrags/ug_storage.h"
#include "ultrags/ug_s4.h"
#include "ultrags/ug_led_diag.h"
#endif

board_type_t BOARD_TYPE;

#ifdef PSRAM
#include "psram_spi.h"
psram_spi_inst_t psram_spi;
psram_spi_inst_t* async_spi_inst;
#endif
#ifndef UG_ISA_PM
#include "isa_io.pio.h"   // PicoGUS pin constants; PicoMEM pins live in boards/picomem1.h
#endif
#ifdef UG_ISA_POSTED
#include "ug_posted_iow.pio.h"
#include "ultrags/ug_posted.h"
#define iow_program ug_posted_iow_program
#define iow_program_init ug_posted_iow_program_init
#endif
#ifdef UG_ISA_EARLY_READ
#include "ug_handshake_ior.pio.h"
#include "ultrags/ug_handshake.h"
#ifdef UG_PICOW_NE2000
#include "ne2000/ug_picow_net.h"
#endif
#define ior_program ug_handshake_ior_program
#define ior_program_init ug_handshake_ior_program_init
#elif defined(UG_ISA_COMPAT_READ)
#include "ug_compat_ior.pio.h"
#include "ultrags/ug_compat.h"
#define ior_program ug_compat_ior_program
#define ior_program_init ug_compat_ior_program_init
#elif defined(UG_ISA_PM)
#include "ultrags/ug_pm.h"
#endif


#ifdef ASYNC_UART
#include "stdio_async_uart.h"
#endif 
// UART_TX_PIN is defined in isa_io.pio.h
#define UART_RX_PIN (-1)
#define UART_ID     uart0
#define BAUD_RATE   230400

uint LED_PIN;

#include "M62429/M62429.h"
M62429* m62429;


#ifdef SOUND_SB
#ifdef SOUND_WSS
#include "ad1848/ad1848.h"
static constexpr uint16_t wss_port_test = 0x13;
static uint8_t wss_config = 0b00001010; // DMA 1 and IRQ 7
#else
#include "sbdsp/sbdsp.h"
#endif
static uint16_t sb_port_test;
#endif
#ifdef SOUND_OPL
#include "opl.h"
void play_adlib(void);
#if OPL_CMD_BUFFER
#include "include/cmd_buffers.h"
cms_buffer_t opl_cmd_buffer = { {0}, 0, 0 };
#else
extern "C" void OPL_Pico_WriteRegister(unsigned int reg_num, unsigned int value);
static uint16_t opl_addr;
#endif // OPL_CMD_BUFFER
#if AUDIO_CALLBACK_CORE0
extern void audio_sample_handler(void);
#endif // AUDIO_CALLBACK_CORE0
#endif // SOUND_OPL

#ifdef CDROM
static uint16_t cdrom_port_test;
extern "C" void MKE_WRITE(uint16_t address, uint8_t value);
extern "C" uint8_t MKE_READ(uint16_t address);
extern "C" void mke_init();

#include "cdrom/cdrom.h"
#include "cdrom/cdrom_image_manager.h"
cdrom_t cdrom;

static uint32_t cur_read_idx;
#endif

#ifdef SOUND_GUS
#include "gus/gus-x.cpp"
#include "isa/isa_dma.h"
dma_inst_t dma_config;
static uint16_t gus_port_test;
void play_gus(void);
#endif


#ifdef SOUND_MPU
#include "mpu401/export.h"
#ifdef MPU_ONLY
void play_mpu(void);
#endif
#endif

#if SOUND_TANDY || SOUND_CMS
#include "include/cmd_buffers.h"
#include "square/square.h"
void play_psg(void);
#endif
#if SOUND_TANDY
tandy_buffer_t tandy_buffer = { {0}, 0, 0 };
#endif
#if SOUND_CMS
static uint8_t cms_detect = 0xFF;
cms_buffer_t cms_buffer = { {0}, 0, 0 };
#endif


#ifdef NE2000
extern "C" {
#include "ne2000/ne2000.h"
}
void play_ne2000(void);
#endif


#ifdef USB_JOYSTICK
#include "usb_hid/joy.h"
extern "C" joystate_struct_t joystate_struct;
uint8_t joystate_bin;
#include "hardware/pwm.h"
#endif
#ifdef USB_MOUSE
#include "mouse/8250uart.h"
#include "mouse/sermouse.h"
#endif
#ifdef USB_ONLY
void play_usb(void);
#endif

#if SOUND_GUS || SOUND_SB || SOUND_OPL || CDROM || SOUND_TANDY || SOUND_CMS
#include "audio/volctrl.h"
#endif


#include "ultrags/ug_config.h"
#ifdef SOUND_ULTRAGS
#include "ultrags/ug_minimal.h"
#include "ultrags/ug_hwmap.h"
void play_ultrags(void);
#endif
#if defined(SOUND_ULTRAGS)
#define ACTIVE_MODE ULTRAGS_MODE
#elif defined(SOUND_GUS)
#define ACTIVE_MODE GUS_MODE
#elif SOUND_TANDY || SOUND_CMS
#define ACTIVE_MODE PSG_MODE
#elif defined(SOUND_SB)
#define ACTIVE_MODE SB_MODE
#elif defined(SOUND_OPL)
#define ACTIVE_MODE ADLIB_MODE
#elif defined(MPU_ONLY)
#define ACTIVE_MODE MPU_MODE
#elif defined(USB_ONLY)
#define ACTIVE_MODE USB_MODE
#elif defined(NE2000)
#define ACTIVE_MODE NE2000_MODE
#else
#define ACTIVE_MODE INVALID_MODE
#endif

// PicoGUS control and data ports
static bool control_active = false;
static uint8_t sel_reg = 0;
#ifdef UG_CONFIG_PROBE
#include "ultrags/ug_config_probe.h"
static ug_config_probe config_probe={0,255,255,0xa0,0};
#endif
#ifdef UG_CONFIG_TRACE
// Temporary read-only diagnostic registers, never part of the native API.
// +1C=accepted selector, +1D=last raw selector write, +1E=CONFIG read count,
// +1F=last CONFIG capture flags. Read only via known BASE after failed discovery.
static uint8_t ug_trace_write=0xff,ug_trace_reads,ug_trace_flags;
#endif
static uint32_t cur_read = 0;
static uint32_t cur_write = 0;
static bool queueReboot = false;

Settings settings;
void processSettings(void);

#ifdef SOUND_ULTRAGS
static unsigned ug_pending_wtvol;
void ug_board_maintenance(void) {
    unsigned pending=__atomic_exchange_n(&ug_pending_wtvol,0,__ATOMIC_ACQUIRE);
    if(pending && BOARD_TYPE==PICOGUS_2) m62429->setVolume(M62429_BOTH,pending-1);
}
#endif
static void wtvol_from_mixer(uint8_t volume) {
    settings.Global.waveTableVolume = volume;
#ifdef SOUND_ULTRAGS
    __atomic_store_n(&ug_pending_wtvol,(unsigned)volume+1,__ATOMIC_RELEASE);
#else
    if (BOARD_TYPE == PICOGUS_2) {
        m62429->setVolume(M62429_BOTH, volume);
    }
#endif
}

#define IOW_PIO_SM 0
#define IOR_PIO_SM 1
#ifdef UG_BOARD_PICOMEM1
#define ISA_IOW_PIN PM1_PIN_IOW
#else
#define ISA_IOW_PIN IOW_PIN
#endif

#ifdef UG_GS_STATUS_FAST
#ifdef UG_ADLIB
const char* firmware_string = PICO_PROGRAM_NAME "-adlib-r3 v" PICO_PROGRAM_VERSION_STRING;
#else
const char* firmware_string = PICO_PROGRAM_NAME "-gsturbo-r17 v" PICO_PROGRAM_VERSION_STRING;
#endif
#elif defined(UG_CONFIG_CATALOG_FAST)
const char* firmware_string = PICO_PROGRAM_NAME "-cfgfast-r12 v" PICO_PROGRAM_VERSION_STRING;
#elif defined(UG_CONFIG_PROBE)
const char* firmware_string = PICO_PROGRAM_NAME "-cfgprobe-r11 v" PICO_PROGRAM_VERSION_STRING;
#elif defined(UG_CONFIG_TRACE)
const char* firmware_string = PICO_PROGRAM_NAME "-cfgtrace v" PICO_PROGRAM_VERSION_STRING;
#elif defined(UG_ISA_COMPAT_READ)
#ifdef UG_LED_DIAG
const char* firmware_string = PICO_PROGRAM_NAME "-compat-r10-led v" PICO_PROGRAM_VERSION_STRING;
#else
const char* firmware_string = PICO_PROGRAM_NAME "-compat-r10 v" PICO_PROGRAM_VERSION_STRING;
#endif
#else
const char* firmware_string = PICO_PROGRAM_NAME " v" PICO_PROGRAM_VERSION_STRING;
#endif

static uint8_t basePort_low;
#ifdef UG_PICOW_NE2000
static bool net_base_low_discarded;
#endif
static uint8_t mouseSensitivity_low;
static uint8_t picogus_dataLatch_low;
#ifdef UG_ISA_POSTED
static ug_config_fence posted_config_fence;
static unsigned posted_config_index;
static bool posted_config_active;
static bool posted_config_blocked(void) { return posted_config_active && posted_config_fence.blocked[posted_config_index]; }
static bool posted_config_idle(bool live) { return posted_config_active?posted_config_fence.idle[posted_config_index]:live; }
#endif

__force_inline void select_picogus(uint8_t value) {
    // printf("select picogus %x\n", value);
    sel_reg = value;
    ug_config_select(&ug_cfg,value);
#ifdef UG_CONFIG_PROBE
    if(value==CMD_FW_CATALOG) ug_config_probe_begin(&config_probe);
#endif
    if (ug_config_selector(value)) return;
#ifdef UG_ISA_POSTED
    if(posted_config_blocked()) return;
#endif
#ifdef UG_PICOW_NE2000
    if (value == CMD_NE2KPORT) {
        basePort_low=0;
        net_base_low_discarded=ug_config_busy(&ug_cfg);
        return;
    }
    if (value >= CMD_WIFISSID && value <= CMD_WIFISCAN) {
        sf_net_select(value);
        return;
    }
#endif
    if (ug_config_busy(&ug_cfg)) return;
#ifdef UG_ISA_POSTED
    if (!ug_config_posted_selector(value)) {
        ug_cfg.result=0x14; control_active=false; return;
    }
#endif
    switch (sel_reg) {
    case CMD_MAGIC: // Magic string
    case CMD_PROTOCOL: // Protocol version
        break;
    case CMD_FWSTRING: // Firmware string
        cur_read = 0;
        break;
    case CMD_BOOTMODE: // Mode (GUS, OPL, MPU, etc...)
        break;
    case CMD_GUSPORT: // GUS Base port
    case CMD_OPLPORT: // Adlib Base port
    case CMD_SBPORT: // SB Base port
    case CMD_MPUPORT: // MPU Base port
    case CMD_TANDYPORT: // Tandy Base port
    case CMD_CMSPORT: // CMS Base port
        basePort_low = 0;
        break;
    case CMD_JOYEN: // enable joystick
        break;
    case CMD_GUSBUF: // Audio buffer size
    case CMD_GUSDMA: // DMA interval
    case CMD_GUS44K: // Force 44k
        break;
    case CMD_WTVOL: // Wavetable mixer volume
        break;
    case CMD_MPUDELAY: // MPU sysex delay
    case CMD_MPUFAKE: // MPU fake all notes off
        break;
    case CMD_OPLWAIT: // Adlib speed sensitive fix
        break;
    case CMD_MOUSEPORT:
        basePort_low = 0;
        break;
    case CMD_MOUSEPROTO:
    case CMD_MOUSERATE:
    case CMD_MOUSESEN:
        break;
    case CMD_NE2KPORT:
        basePort_low = 0;
        break;
    case CMD_WIFISSID:
        memset(settings.WiFi.ssid, 0, sizeof(settings.WiFi.ssid));
        cur_write = 0;
        break;
    case CMD_WIFIPASS:
        memset(settings.WiFi.password, 0, sizeof(settings.WiFi.password));
        cur_write = 0;
        break;
    case CMD_WIFIAPPLY:
    case CMD_WIFISTAT:
        break;
    case CMD_CDPORT: // CMS Base port
        basePort_low = 0;
        break;
    case CMD_CDLIST:
#ifdef CDROM
        if (cdrom.image_status == CD_STATUS_IDLE || cdrom.image_status == CD_STATUS_ERROR) {
            cdrom.image_status = CD_STATUS_BUSY;
            cdrom.image_command = CD_COMMAND_IMAGE_LIST;
            // puts("cdimages start");
        }
        // puts("cdimages read");
        cur_read = 0;
        cur_read_idx = 0;
#endif
        break;
    case CMD_SBTYPE:
    case CMD_SBIRQ:
    case CMD_SBDMA:
    case CMD_SBOPTS:
    case CMD_CDSTATUS:
    case CMD_CDLOAD:
    case CMD_CDAUTOADV:
    case CMD_MAINVOL:
    case CMD_OPLVOL:
    case CMD_SBVOL:
    case CMD_CDVOL:
    case CMD_GUSVOL:
    case CMD_PSGVOL:
        break;
    case CMD_CDNAME:
        cur_write = 0;
    case CMD_CDERROR:
        cur_read = 0;
        break;
    case CMD_SAVE: // Select save settings register
    case CMD_REBOOT: // Select reboot register
    case CMD_DEFAULTS: // Select reset to defaults register
        break;
    case CMD_HWTYPE: // Hardware version
        break;
    case CMD_FLASH: // Firmware write mode
#if defined(UG_ISA_POSTED) || defined(UG_PICOW_NE2000)
        // The legacy updater stops core 1 even during an active radio transfer.
        ug_cfg.result=0x14; control_active=false;
#else
        pico_firmware_start();
#endif
        break;
    default:
        control_active = false;
        break;
    }
}

__force_inline void write_picogus_low(uint8_t value) {
#ifdef UG_ISA_POSTED
    if(posted_config_blocked()) return;
#endif
#ifdef UG_PICOW_NE2000
    if (sel_reg==CMD_NE2KPORT) {
        net_base_low_discarded=ug_config_busy(&ug_cfg);
        if (!net_base_low_discarded) basePort_low=value;
        return;
    }
#endif
    if (ug_config_busy(&ug_cfg)) return;
    if (ug_config_selector(sel_reg) || (sel_reg==CMD_OPLPORT && ug_cfg.active==8)) { ug_config_write(&ug_cfg,false,value,ug_runtime_idle()); return; }
    switch (sel_reg) {
    case CMD_GUSPORT: // GUS Base port
    case CMD_OPLPORT: // Adlib Base port
    case CMD_SBPORT: // SB Base port
    case CMD_MPUPORT: // MPU Base port
    case CMD_TANDYPORT: // Tandy Base port
    case CMD_CMSPORT: // CMS Base port
    case CMD_MOUSEPORT:  // USB Mouse port (0 - disabled)
    case CMD_CDPORT:  // USB Mouse port (0 - disabled)
        basePort_low = value;
        break;
    case CMD_MOUSESEN:  // USB Mouse Sensitivity (8.8 fixedpoint)
        mouseSensitivity_low = value;
        break;
    }
}

__force_inline void write_picogus_high(uint8_t value) {
#ifdef UG_ISA_POSTED
    if(posted_config_blocked()) return;
#endif
    if (ug_config_busy(&ug_cfg)) {
#ifdef UG_PICOW_NE2000
        sf_net_discard_write(sel_reg);
#endif
        return;
    }
#ifdef UG_PICOW_NE2000
    if (sel_reg >= CMD_WIFISSID && sel_reg <= CMD_WIFISCAN) {
        sf_net_cfg_write(&settings, sel_reg, value);
        return;
    }
#endif
    if (ug_config_selector(sel_reg) || (sel_reg==CMD_OPLPORT && ug_cfg.active==8) || sel_reg==CMD_BOOTMODE || sel_reg==CMD_SAVE) {
        bool idle=sel_reg==CMD_UG_GS_ALIASES?ug_runtime_gs_idle():ug_runtime_idle();
#ifdef UG_ISA_POSTED
        idle=posted_config_idle(idle);
#endif
        ug_config_write(&ug_cfg,true,value,idle); return;
    }
    switch (sel_reg) {
    case CMD_GUSPORT: // GUS Base port
        settings.GUS.basePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
#ifdef SOUND_GUS
        gus_port_test = settings.GUS.basePort >> 4 | 0x10;
#endif
        break;
    case CMD_OPLPORT: // Adlib Base port
        settings.SB.oplBasePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
        break;
    case CMD_SBPORT: // SB Base port
        settings.SB.basePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
#ifdef SOUND_SB
        sb_port_test = settings.SB.basePort >> 4;
#endif
        break;
    case CMD_MPUPORT: // MPU Base port
        settings.MPU.basePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
        break;
    case CMD_TANDYPORT: // Tandy Base port
        settings.Tandy.basePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
        break;
    case CMD_CMSPORT: // CMS Base port
        settings.CMS.basePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
        break;
    case CMD_JOYEN: // enable joystick
        settings.Joy.basePort = value ? 0x201u : 0xffff;
        break;
    case CMD_GUSBUF: // GUS audio buffer size
        // Value is sent by pgusinit as the size - 1, so we need to add 1 back to it
        settings.GUS.audioBuffer = value + 1;
#ifdef SOUND_GUS
        GUS_SetAudioBuffer(settings.GUS.audioBuffer);
#endif
        break;
    case CMD_GUSDMA: // GUS DMA interval
        settings.GUS.dmaInterval = value;
#ifdef SOUND_GUS
        GUS_SetDMAInterval(settings.GUS.dmaInterval);
#endif
        break;
    case CMD_GUS44K: // Force 44k output
        settings.GUS.force44k = value;
#ifdef SOUND_GUS
        GUS_SetFixed44k(settings.GUS.force44k);
#endif
        break;
    case CMD_WTVOL: // Wavetable mixer volume
        wtvol_from_mixer(value);
        break;
    case CMD_MPUDELAY: // MPU SYSEX delay
        settings.MPU.delaySysex = value;
#ifdef SOUND_MPU
        MPU401_Init(settings.MPU.delaySysex, settings.MPU.fakeAllNotesOff);
#endif
        break;
    case CMD_MPUFAKE: // MPU fake all notes off
        settings.MPU.fakeAllNotesOff = value;
#ifdef SOUND_MPU
        MPU401_Init(settings.MPU.delaySysex, settings.MPU.fakeAllNotesOff);
#endif
        break;
    case CMD_OPLWAIT: // Adlib speed sensitive fix
        settings.SB.oplSpeedSensitive = value;
        break;
        
    case CMD_SBTYPE:
        settings.SB16.sbType = value;
#ifdef SOUND_SB
        sbdsp_set_type(value);
#endif
        break;
    case CMD_SBIRQ:
        settings.SB16.irq = value;
#ifdef SOUND_SB
        sbdsp_set_irq(value);
#endif
        break;
    case CMD_SBDMA:
        settings.SB16.dma = value;
#ifdef SOUND_SB
        sbdsp_set_dma(value);
#endif
        break;
    case CMD_SBOPTS:
        settings.SB16.options = value;
#ifdef SOUND_SB
        sbdsp_set_options(value);
#endif
        break;
    case CMD_MOUSEPORT:  // USB Mouse port (0 - disabled)
        settings.Mouse.basePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
        break;
    case CMD_MOUSEPROTO:  // USB Mouse protocol
        settings.Mouse.protocol = value;
#ifdef USB_MOUSE
        sermouse_set_protocol(settings.Mouse.protocol);
#endif
        break;
    case CMD_MOUSERATE:  // USB Mouse Report Rate
        settings.Mouse.reportRate = value;
#ifdef USB_MOUSE
        sermouse_set_report_rate_hz(settings.Mouse.reportRate);
#endif
        break;
    case CMD_MOUSESEN:  // USB Mouse Sensitivity (8.8 fixedpoint)
        settings.Mouse.sensitivity = (value << 8) | (mouseSensitivity_low & 0xFF);
#ifdef USB_MOUSE
        sermouse_set_sensitivity(settings.Mouse.sensitivity);
#endif
        break;
    case CMD_NE2KPORT: { // NE2000 Base port
        const uint16_t base = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
#ifdef UG_PICOW_NE2000
        if (net_base_low_discarded ||
            !ug_picow_net_base_valid(base, settings.UltraGS.basePort, settings.UltraGS.bulkAlias)) {
            ug_cfg.result=2;
            break;
        }
        sf_net_set_base(base);
        ug_cfg.result=0;
#endif
        settings.NE2K.basePort = base;
        break;
    }
    case CMD_WIFISSID:
        settings.WiFi.ssid[cur_write++] = value;
        break;
    case CMD_WIFIPASS:
        settings.WiFi.password[cur_write++] = value;
        /* printf("%s\n", settings.WiFi.password); */
        break;
    case CMD_WIFIAPPLY:
        DBG_PRINTF("Applying wifi settings: %s %s\n", settings.WiFi.ssid, settings.WiFi.password);
#ifdef PICOW
        PG_Wifi_Connect(settings.WiFi.ssid, settings.WiFi.password);
#endif
        break;
    case CMD_WIFISTAT:
#ifdef PICOW
        multicore_fifo_push_blocking(FIFO_WIFI_STATUS);
#endif
        break;
    case CMD_CDPORT: // CD Base port
        settings.CD.basePort = (value || basePort_low) ? ((value << 8) | basePort_low) : 0xFFFF;
#ifdef CDROM
        cdrom_port_test = settings.CD.basePort >> 4;
#endif
        break;
#ifdef CDROM
    case CMD_CDLOAD: // Load CD image
        cdrom.image_data = value;
        cdrom.image_status = CD_STATUS_BUSY;
        cdrom.image_command = CD_COMMAND_IMAGE_LOAD_INDEX;
        break;
    case CMD_CDNAME:
        if (!cur_write) {
            memset(cdrom.image_path, 0, sizeof(cdrom.image_path));
        }
        cdrom.image_path[cur_write++] = value;
        if (!value) {
            cur_write = 0;
            cdrom.image_status = CD_STATUS_BUSY;
            cdrom.image_command = CD_COMMAND_IMAGE_LOAD;
        }
        break;
#endif
    case CMD_CDAUTOADV: // enable auto advance of CD image on USB reinsert
        settings.CD.autoAdvance = value;
#ifdef CDROM
        cdman_set_autoadvance(settings.CD.autoAdvance);
#endif
        break;

    case CMD_MAINVOL: // Set the volume for CD Audio
        settings.Volume.mainVol = value;
#ifdef SOUND_ULTRAGS
        ug_storage_main_volume(value);
#endif
#if SOUND_GUS || SOUND_SB || SOUND_OPL || CDROM || SOUND_TANDY || SOUND_CMS
        set_volume(CMD_MAINVOL);
#endif
        break;
    case CMD_OPLVOL: // Set the volume for Adlib
        settings.Volume.oplVol = value;
#ifdef SOUND_ULTRAGS
        ug_opl_volume(value);
#endif
#ifdef SOUND_OPL
        set_volume(CMD_OPLVOL);
#endif
        break;
    case CMD_SBVOL: // Set the volume for Sound Blaster
        settings.Volume.sbVol = value;
#ifdef SOUND_SB
        set_volume(CMD_SBVOL);
#endif
        break;
        case CMD_CDVOL: // Set the volume for CD Audio
        settings.Volume.cdVol = value;
#ifdef CDROM
        set_volume(CMD_CDVOL);
#endif
        break;
        case CMD_GUSVOL: // Set the volume for GUS
        settings.Volume.gusVol = value;
#ifdef SOUND_GUS
        set_volume(CMD_GUSVOL);
#endif
        break;
        case CMD_PSGVOL: // Set the volume for PSG
        settings.Volume.psgVol = value;
#if SOUND_TANDY || SOUND_CMS
        set_volume(CMD_PSGVOL);
#endif
        break;

    // For multifw
    case CMD_REBOOT:
        queueReboot = true;
        break;
    case CMD_DEFAULTS:
#ifdef UG_ISA_POSTED
        if (!posted_config_idle(ug_runtime_idle())) { ug_cfg.result=5; break; }
#else
        if (!ug_runtime_idle()) { ug_cfg.result=5; break; }
#endif
#ifdef UG_PICOW_NE2000
        if (!sf_net_reset_profile()) { ug_cfg.result=5; break; }
#endif
        getDefaultSettings(&settings);
#ifdef UG_PICOW_NE2000
        sf_net_set_base(settings.NE2K.basePort);
        ug_cfg.result=0;
#endif
        processSettings();
        break;
    case CMD_FLASH: // Firmware write
#if defined(UG_ISA_POSTED) || defined(UG_PICOW_NE2000)
        ug_cfg.result=0x14; /* Unsupported in the bounded posted front-end. */
#else
        pico_firmware_write(value);
#endif
        break;
    }
}

__force_inline uint8_t read_picogus_low(void) {
#ifdef UG_PICOW_NE2000
    if (sel_reg == CMD_WIFISCAN) return 0x53;
#endif
    if (ug_config_selector(sel_reg) || (sel_reg==CMD_OPLPORT && ug_cfg.active==8)) return ug_config_read(&ug_cfg,false);
    switch (sel_reg) {
    case CMD_GUSPORT: // GUS Base port
        return settings.GUS.basePort == 0xFFFF ? 0 : (settings.GUS.basePort & 0xFF);
    case CMD_OPLPORT: // Adlib Base port
        return settings.SB.oplBasePort == 0xFFFF ? 0 : (settings.SB.oplBasePort & 0xFF);
    case CMD_SBPORT: // SB Base port
        return settings.SB.basePort == 0xFFFF ? 0 : (settings.SB.basePort & 0xFF);
    case CMD_MPUPORT: // MPU Base port
        return settings.MPU.basePort == 0xFFFF ? 0 : (settings.MPU.basePort & 0xFF);
    case CMD_TANDYPORT: // Tandy Base port
        return settings.Tandy.basePort == 0xFFFF ? 0 : (settings.Tandy.basePort & 0xFF);
    case CMD_CMSPORT: // CMS Base port
        return settings.CMS.basePort == 0xFFFF ? 0 : (settings.CMS.basePort & 0xFF);
    case CMD_MOUSEPORT:  // USB Mouse port (0 - disabled)
        return settings.Mouse.basePort == 0xFFFF ? 0 : (settings.Mouse.basePort & 0xFF);
    case CMD_MOUSESEN:  // USB Mouse Sensitivity (8.8 fixedpoint)
        return settings.Mouse.sensitivity & 0xFF;
    case CMD_NE2KPORT:  // NE2000 Base port (0 - disabled)
        return settings.NE2K.basePort == 0xFFFF ? 0 : (settings.NE2K.basePort & 0xFF);
    case CMD_CDPORT: // SB Base port
        return settings.CD.basePort == 0xFFFF ? 0 : (settings.CD.basePort & 0xFF);
    default:
        return 0x0;
    }
}

__force_inline uint8_t read_picogus_high(void) {
#ifdef UG_PICOW_NE2000
    if (sel_reg == CMD_WIFISCAN) return sf_net_scan_read();
    if (sel_reg == CMD_WIFISTAT) return sf_net_status_read();
#endif
    if (ug_config_selector(sel_reg) || (sel_reg==CMD_OPLPORT && ug_cfg.active==8)) return ug_config_read(&ug_cfg,true);
    uint8_t ret;
    switch (sel_reg) {
    case CMD_MAGIC:  // PicoGUS magic string
        return 0xdd;
    case CMD_PROTOCOL:  // PicoGUS protocol version
        return PICOGUS_PROTOCOL_VER;
    case CMD_FWSTRING: // Firmware string
        ret = firmware_string[cur_read++];
        if (ret == 0) { // Null terminated
            cur_read = 0;
        }
        return ret;
    case CMD_BOOTMODE: // Mode (GUS, OPL, MPU, etc...)
        return settings.startupMode;
    case CMD_GUSPORT: // GUS Base port
        return settings.GUS.basePort == 0xFFFF ? 0 : (settings.GUS.basePort >> 8);
    case CMD_OPLPORT: // Adlib Base port
        return settings.SB.oplBasePort == 0xFFFF ? 0 : (settings.SB.oplBasePort >> 8);
    case CMD_SBPORT: // SB Base port
        return settings.SB.basePort == 0xFFFF ? 0 : (settings.SB.basePort >> 8);
    case CMD_MPUPORT: // MPU Base port
        return settings.MPU.basePort == 0xFFFF ? 0 : (settings.MPU.basePort >> 8);
    case CMD_TANDYPORT: // Tandy Base port
        return settings.Tandy.basePort == 0xFFFF ? 0 : (settings.Tandy.basePort >> 8);
    case CMD_CMSPORT: // CMS Base port
        return settings.CMS.basePort == 0xFFFF ? 0 : (settings.CMS.basePort >> 8);
    case CMD_JOYEN: // enable joystick
        return settings.Joy.basePort == 0x201u;
    case CMD_GUSBUF: // GUS audio buffer size
        return settings.GUS.audioBuffer - 1;
    case CMD_GUSDMA: // GUS DMA interval
        return settings.GUS.dmaInterval;
    case CMD_GUS44K: // Force 44k output
        return settings.GUS.force44k;
    case CMD_WTVOL: // Wavetable mixer volume
        return (BOARD_TYPE == PICOGUS_2) ? m62429->getVolume(0) : 0;
    case CMD_MPUDELAY: // SYSEX delay
        return settings.MPU.delaySysex;
    case CMD_MPUFAKE: // MPU fake all notes off
        return settings.MPU.fakeAllNotesOff;
    case CMD_OPLWAIT: // Adlib speed sensitive fix
        return settings.SB.oplSpeedSensitive;
    case CMD_MOUSEPORT:  // USB Mouse port (0 - disabled)
        return settings.Mouse.basePort == 0xFFFF ? 0 : (settings.Mouse.basePort >> 8);
    case CMD_MOUSEPROTO:  // USB Mouse protocol
        return settings.Mouse.protocol;
    case CMD_MOUSERATE:  // USB Mouse Report Rate
        return settings.Mouse.reportRate;
    case CMD_MOUSESEN:  // USB Mouse Sensitivity (8.8 fixedpoint)
        return settings.Mouse.sensitivity >> 8;
    case CMD_NE2KPORT: // NE2000 Base port
        return settings.NE2K.basePort == 0xFFFF ? 0 : (settings.NE2K.basePort >> 8);
    case CMD_SBTYPE:   // SB type
        return settings.SB16.sbType;
    case CMD_SBIRQ:    // SB IRQ
        return settings.SB16.irq;
    case CMD_SBDMA:    // SB DMA
        return settings.SB16.dma;
    case CMD_SBOPTS:   // SB Options
        return settings.SB16.options;
    /*
    case CMD_WIFISSID:
        break;
    case CMD_WIFIPASS:
        break;
    */
    case CMD_WIFISTAT:
#ifdef PICOW
        return PG_Wifi_ReadStatusStr();
#else
        return 0;
#endif
        break;
    case CMD_CDPORT: // CD Base port
        return settings.CD.basePort == 0xFFFF ? 0 : (settings.CD.basePort >> 8);
#ifdef CDROM
    case CMD_CDSTATUS:
        // printf("cdstatus %x\n", cdrom.image_status);
        return cdrom.image_status;
    case CMD_CDLIST:
        if (cur_read_idx == cdrom.image_count) { // If end of the images
            cur_read_idx = cur_read = 0;
            cdrom.image_status = CD_STATUS_IDLE;
            cdman_list_images_free(cdrom.image_list, cdrom.image_count);
            return 0x04; // EOT
        }
        ret = cdrom.image_list[cur_read_idx][cur_read++];
        DBG_PUTCHAR(ret);
        if (ret == 0) { // Null terminated
            ++cur_read_idx;
            cur_read = 0;
        }
        return ret;
    case CMD_CDLOAD: // Load CD image
        return cdman_current_image_index();
    case CMD_CDNAME: // Firmware string
        ret = cdrom.image_path[cur_read++];
        if (ret == 0) { // Null terminated
            cur_read = 0;
        }
        return ret;
    case CMD_CDERROR: // Error string
        ret = cdrom.error_str[cur_read++];
        if (ret == 0) { // Null terminated
            cur_read = 0;
        }
        return ret;
#endif
    case CMD_CDAUTOADV: // enable joystick
        return settings.CD.autoAdvance;
    case CMD_MAINVOL: // CD audio volume
        return settings.Volume.mainVol;
    case CMD_OPLVOL: // Adlib volume
        return settings.Volume.oplVol;
    case CMD_SBVOL: // Sound Blaster volume
        return settings.Volume.sbVol;
    case CMD_CDVOL: // CD audio volume
        return settings.Volume.cdVol;
    case CMD_GUSVOL: // GUS volume
        return settings.Volume.gusVol;
    case CMD_PSGVOL: // PSG volume
        return settings.Volume.psgVol;
    case CMD_HWTYPE: // Hardware version
        return BOARD_TYPE;
    case CMD_FLASH:
#if defined(UG_ISA_POSTED) || defined(UG_PICOW_NE2000)
        return PICO_FIRMWARE_ERROR;
#else
        // Get status of firmware write
        return pico_firmware_getStatus();
#endif
    default:
        return 0xff;
    }
}


void processSettings(void) {
#if defined(SOUND_GUS)
    set_volume(CMD_GUSVOL);
#elif (SOUND_TANDY || SOUND_CMS)
    set_volume(CMD_PSGVOL);
#elif defined(SOUND_SB)
    set_volume(CMD_SBVOL);
    set_volume(CMD_OPLVOL);
#elif defined(SOUND_OPL)
    set_volume(CMD_OPLVOL);
#elif defined(MPU_ONLY)
#elif defined(USB_ONLY)
#elif defined(NE2000)
#else
#endif
#ifdef SOUND_SB
    sb_port_test = settings.SB.basePort >> 4;
#endif
#ifdef SOUND_GUS
    gus_port_test = settings.GUS.basePort >> 4 | 0x10;
    GUS_SetFixed44k(settings.GUS.force44k);
    GUS_SetAudioBuffer(settings.GUS.audioBuffer);
    GUS_SetDMAInterval(settings.GUS.dmaInterval);
#endif
#ifdef USB_MOUSE
    sermouse_set_protocol(settings.Mouse.protocol);
    sermouse_set_report_rate_hz(settings.Mouse.reportRate);
    sermouse_set_sensitivity(settings.Mouse.sensitivity);
#endif
#ifdef CDROM
    cdrom_port_test = settings.CD.basePort >> 4;
    DBG_PRINTF("cdrom base port: %x\n", settings.CD.basePort);
    cdman_set_autoadvance(settings.CD.autoAdvance);
#endif
    wtvol_from_mixer(settings.Global.waveTableVolume);
#ifdef SOUND_ULTRAGS
    ug_storage_main_volume(settings.Volume.mainVol);
    ug_opl_volume(settings.Volume.oplVol);
#endif
#ifdef SOUND_SB
    sbdsp_set_wtvol_passthrough(&settings.Global.waveTableVolume, wtvol_from_mixer);
#endif
}


static constexpr uint32_t IO_WAIT = 0xffffffffu;
static constexpr uint32_t IO_END = 0x0u;
// OR with 0x0000ff00 is required to set pindirs in the PIO
static constexpr uint32_t IOR_SET_VALUE = 0x0000ff00u;

#ifdef UG_CONFIG_CATALOG_FAST
/* UG_SCALAR_CACHE_BEGIN: core0 only. These selectors are pure and can change
 * only through a CONFIG write or reboot. RESULT/BUSY and consuming streams
 * deliberately remain outside this preview. Refresh before write completion,
 * so an immediate following read observes the committed value. */
static uint8_t ug_scalar_reply[2]; /* HIGH at even address, LOW at odd. */
static bool ug_scalar_valid;
static __attribute__((noinline)) void ug_prepare_config_scalar(void) {
    ug_scalar_valid=false;
    switch(sel_reg) {
    case CMD_MAGIC: case CMD_PROTOCOL: case CMD_BOOTMODE: case CMD_HWTYPE:
    case CMD_UG_BASE: case CMD_UG_ALIAS: case CMD_UG_GS_ALIASES:
    case CMD_FW_ACTIVE: case CMD_FW_BOOT_RESULT: case CMD_OPLPORT:
        ug_scalar_reply[1]=read_picogus_low();
        ug_scalar_reply[0]=read_picogus_high();
        ug_scalar_valid=true;
        break;
    default:break;
    }
}
/* UG_SCALAR_CACHE_END */
#endif

#ifdef UG_ISA_EARLY_READ
#define ISA_PIO_PUT(pio,sm,value) ug_handshake_put(sm,value)
#elif defined(UG_ISA_COMPAT_READ)
// IOR verdicts become relocated PCs for the classifier (see ug_compat.h).
#define ISA_PIO_PUT(pio,sm,value) ug_compat_put(pio,sm,value)
#elif defined(UG_ISA_PM)
// PicoMEM: the PIO holds every captured cycle; core 0 answers each one.
#define ISA_PIO_PUT(pio,sm,value) ug_pm_put(pio,sm,value)
#else
#define ISA_PIO_PUT(pio,sm,value) pio_sm_put(pio,sm,value)
#endif

#ifdef UG_ADLIB
/* OPL timer expiry is detected by a one-shot core0 alarm, never by polling
 * in the ISA loop: every loop iteration sits between a bus capture and its
 * IOCHRDY reply. A flag stays set until the host resets it, so one short
 * IRQ per timer start/reset is the whole cost. Alarm 1 (LED) and 2 (core1
 * guard) are taken; the SDK pool uses 3. */
enum { UG_OPL_ALARM=0 };
void ug_opl_timer_schedule(void) {
    if(!ug_opl_timer_poll_needed) { timer_hw->armed=1u<<UG_OPL_ALARM; return; }
    /* The alarm matches equality on the low 32 bits: a target already in
     * the past would wait 2^32 us, so clamp it just ahead of now. */
    uint32_t now=time_us_32(),target=ug_opl_timer_deadline;
    if((int32_t)(target-now)<2) target=now+2;
    timer_hw->alarm[UG_OPL_ALARM]=target;
}
static void ug_opl_alarm_irq(void) {
    timer_hw->intr=1u<<UG_OPL_ALARM;
    ug_opl_poll(time_us_32());
    ug_opl_timer_schedule();
}
static void ug_opl_alarm_init(void) {
    hardware_alarm_claim(UG_OPL_ALARM);
    irq_set_exclusive_handler(TIMER_IRQ_0,ug_opl_alarm_irq);
    timer_hw->intr=1u<<UG_OPL_ALARM;
    hw_set_bits(&timer_hw->inte,1u<<UG_OPL_ALARM);
    irq_set_enabled(TIMER_IRQ_0,true);
}
#endif

static inline void ug_iow_verdict(uint32_t value) {
#ifndef UG_ISA_POSTED
#ifdef UG_ISA_EARLY_READ
#ifndef UG_PICOW_NE2000
    // Publish a changed native map to PIO before acknowledging the write.
    if (value==IO_END && !ug_handshake_sync_ports(settings.UltraGS.basePort,settings.UltraGS.bulkAlias,ug_config_aliases(&ug_cfg))) return;
#endif
#elif defined(UG_ISA_COMPAT_READ)
    if (value==IO_END && !ug_compat_sync_ports(settings.UltraGS.basePort,settings.UltraGS.bulkAlias,ug_config_aliases(&ug_cfg))) return;
#endif
    ISA_PIO_PUT(pio0,IOW_PIO_SM,value);
#ifdef UG_ISA_COMPAT_READ
    ug_compat_note_write(value);
#endif
#else
    (void)value;
#endif
}
#ifdef SOUND_ULTRAGS
static __force_inline int ug_native_reg(uint16_t port) {
    // Mirror ug_minimal_decode_port, but keep the fast bus-side decode in
    // this translation unit so the compiler can place it before IO_WAIT.
    uint16_t block=port & ~31u;
    if(block==settings.UltraGS.basePort) return port-settings.UltraGS.basePort;
    if(block==settings.UltraGS.bulkAlias) return 0;
    if(port==0xb3 && ug_config_aliases(&ug_cfg)) return 0x13;
    if(port==0xbb && ug_config_aliases(&ug_cfg)) return 0x1b;
    return -1;
}
static __force_inline bool ug_native_port(uint16_t port) {
    return ug_native_reg(port)>=0;
}
#endif
static void apply_iow(uint32_t iow_read) {
    // printf("%x", iow_read);
    uint16_t port = (iow_read >> 8) & 0x3FF;
#ifdef SOUND_ULTRAGS
    // The fixed configuration interface must assert its handshake before
    // native-port decoding. Its address never depends on Ultra GS settings.
    int native_reg=-1;
    if (port >= CONTROL_PORT && port <= DATA_PORT_HIGH) goto config_iow;
#ifdef UG_PICOW_NE2000
    if ((port & ~31u) == settings.NE2K.basePort) {
        sf_net_write(port & 31, (uint8_t)iow_read);
        ug_iow_verdict(IO_END);
        return;
    }
#endif
    if(port==UG_OPL_PORT || port==UG_OPL_PORT+1) {
        ug_iow_verdict(IO_WAIT);
        // Timer registers take effect inside this write, and the expiry
        // alarm must not interleave with that update. A full synth queue
        // is retried with interrupts enabled between attempts.
        for(;;) {
            if(!ug_config_busy(&ug_cfg)) {
                uint32_t saved=save_and_disable_interrupts();
                bool accepted=ug_opl_write(port,(uint8_t)iow_read,time_us_32());
                if(accepted) ug_opl_timer_schedule();
                restore_interrupts(saved);
                if(accepted) break;
            }
#if defined(UG_ISA_COMPAT_READ) || defined(UG_ISA_EARLY_READ) || defined(UG_ISA_PM)
            if(ug_handshake_failed()) return;
#endif
            tight_loop_contents();
        }
        ug_iow_verdict(IO_END); return;
    }
    native_reg=ug_native_reg(port);
    if (native_reg>=0) {
        // Frame/statistics work is not a fast IO_END-only write. Assert the
        // write handshake before calling it (a no-op in the POSTED profile).
        ug_iow_verdict(IO_WAIT);
        ug_minimal_write_decoded(native_reg,(uint8_t)iow_read,time_us_32());
        ug_iow_verdict(IO_END); return;
    }
#endif
    // printf("IOW: %x %x\n", port, iow_read & 0xFF);
#ifdef SOUND_GUS
    if ((port >> 4 | 0x10) == gus_port_test) {
        port -= settings.GUS.basePort;
        switch (port) {
        case 0x8:
        case 0xb:
        case 0x102:
        case 0x103:
        case 0x104:
            // Fast write, don't set iochrdy by writing 0
            ug_iow_verdict(IO_END);
            write_gus(port, iow_read & 0xFF);
            // Fast write - return early as we've already written 0x0u to the PIO
            return;
            break;
        default:
            // gpio_xor_mask(LED_PIN);
            // Slow write, set iochrdy by writing non-0
            ug_iow_verdict(IO_WAIT);
            write_gus(port, iow_read & 0xFF);
            gpio_xor_mask(LED_PIN);
            break;
        }
        // printf("GUS IOW: port: %x value: %x\n", port, value);
        // puts("IOW");
    } else // if follows down below
#endif // SOUND_GUS
#ifdef SOUND_SB
#ifdef SOUND_WSS
    if ((port >> 4) == wss_port_test) {
        ug_iow_verdict(IO_WAIT);
        switch (port & 0xf) {
        // WSS config ports
        case 0 ... 3:
            break;
        // AD1848 ports
        default:
            ad1848_write(port & 0x3, iow_read & 0xFF);
            break;
        }
    } else // if follows down below
#else
    if ((port >> 4) == sb_port_test) {
        switch (port - settings.SB.basePort) {
        // OPL ports: base+0..3 are OPL3 (bank 1 + bank 2).
        // base+8..9 are SB16 duplicates of base+0..1 (bank 1 only).
        case 0x0:
        case 0x8: // OPL bank 1 address
            // Fast write
            ug_iow_verdict(IO_END);
#if OPL_CMD_BUFFER
            opl_cmd_buffer.cmds[opl_cmd_buffer.head].addr = (uint16_t)(iow_read & 0xFF);
#else
            opl_addr = (iow_read & 0xff);
#endif
            // Fast write - return early as we've already written 0x0u to the PIO
            return;
            break;
        case 0x1:
        case 0x9: // OPL bank 1 data
            ug_iow_verdict(IO_WAIT);
#if OPL_CMD_BUFFER
            {
                uint8_t opl_data = iow_read & 0xFF;
                uint8_t opl_addr = (uint8_t)opl_cmd_buffer.cmds[opl_cmd_buffer.head].addr;
                if (opl_addr <= OPL_REG_TIMER_CTRL) {
                    // Timer registers: handle immediately on core 0 so OPL_Pico_PortRead
                    // always sees current timer state without a cross-core race.
                    OPL_Pico_WriteRegister(opl_addr, opl_data);
                } else {
                    opl_cmd_buffer.cmds[opl_cmd_buffer.head++].data = opl_data;
                }
            }
#else
            OPL_Pico_WriteRegister(opl_addr, iow_read & 0xff);
#endif
            break;
        case 0x2: // OPL3 bank 2 address
            // Fast write
            ug_iow_verdict(IO_END);
#if OPL_CMD_BUFFER
            opl_cmd_buffer.cmds[opl_cmd_buffer.head].addr = (uint16_t)(0x100 | (iow_read & 0xFF));
#else
            opl_addr = 0x100 | (iow_read & 0xff);
#endif
            return;
        case 0x3: // OPL3 bank 2 data
            ug_iow_verdict(IO_WAIT);
#if OPL_CMD_BUFFER
            {
                uint8_t opl_data = iow_read & 0xFF;
                uint16_t opl_addr_full = opl_cmd_buffer.cmds[opl_cmd_buffer.head].addr;
                uint8_t opl_addr_low = (uint8_t)(opl_addr_full & 0xFF);
                if (opl_addr_low <= OPL_REG_TIMER_CTRL && !(opl_addr_full & 0x100)) {
                    OPL_Pico_WriteRegister(opl_addr_low, opl_data);
                } else {
                    opl_cmd_buffer.cmds[opl_cmd_buffer.head++].data = opl_data;
                }
            }
#else
            OPL_Pico_WriteRegister(opl_addr, iow_read & 0xff);
#endif
            break;
        // DSP ports
        default:
            ug_iow_verdict(IO_WAIT);
            sbdsp_write(port & 0xF, iow_read & 0xFF);
            break;
        }
    } else // if follows down below
#endif // SOUND_WSS
#endif // SOUND_SB
#ifdef CDROM
    if ((port >> 4) == cdrom_port_test) {      
        ug_iow_verdict(IO_WAIT);
        // putchar('w');
        MKE_WRITE(port, iow_read & 0xFF);
    } else // if follows down below
#endif
#if defined(SOUND_OPL)
    if ((port & 0x3fc) == settings.SB.oplBasePort) {
        // port & 3: 0=bank1-addr, 1=bank1-data, 2=bank2-addr, 3=bank2-data
        switch (port & 3) {
        case 0: // bank 1 address
            // Fast write
            ug_iow_verdict(IO_END);
#if OPL_CMD_BUFFER
            opl_cmd_buffer.cmds[opl_cmd_buffer.head].addr = (uint16_t)(iow_read & 0xFF);
#else
            opl_addr = (iow_read & 0xff);
#endif
            return;
        case 2: // bank 2 address (OPL3 only)
            // Fast write — store with 0x100 bank flag so write_address_hi is used
            ug_iow_verdict(IO_END);
#if OPL_CMD_BUFFER
            opl_cmd_buffer.cmds[opl_cmd_buffer.head].addr = (uint16_t)(0x100 | (iow_read & 0xFF));
#else
            opl_addr = 0x100 | (iow_read & 0xff);
#endif
            return;
        case 1: // bank 1 data
        case 3: // bank 2 data
            ug_iow_verdict(IO_WAIT);
            if (settings.SB.oplSpeedSensitive) {
                busy_wait_us(1); // busy wait for speed sensitive games
            }
#if OPL_CMD_BUFFER
            {
                uint8_t opl_data = iow_read & 0xFF;
                uint16_t opl_addr_full = opl_cmd_buffer.cmds[opl_cmd_buffer.head].addr;
                uint8_t opl_addr_low = (uint8_t)(opl_addr_full & 0xFF);
                if (opl_addr_low <= OPL_REG_TIMER_CTRL && !(opl_addr_full & 0x100)) {
                    // Timer registers (bank 1 only): handle immediately on core 0
                    OPL_Pico_WriteRegister(opl_addr_low, opl_data);
                } else {
                    opl_cmd_buffer.cmds[opl_cmd_buffer.head++].data = opl_data;
                }
            }
#else
            OPL_Pico_WriteRegister(opl_addr, iow_read & 0xff);
#endif
            break;
        }
    } else // if follows down below
#endif // SOUND_OPL
#ifdef SOUND_TANDY
    if (port == settings.Tandy.basePort) {
        ug_iow_verdict(IO_END);
        tandy_buffer.cmds[tandy_buffer.head++] = iow_read & 0xFF;
        return;
    } else // if follows down below
#endif // SOUND_TANDY
#ifdef USB_JOYSTICK
    if (port == settings.Joy.basePort) {
        ug_iow_verdict(IO_END);
        // Set times in # of cycles (affected by clkdiv) for each PWM slice to count up and wrap back to 0
        // TODO better calibrate this
        // GUS w/ gravis gamestick -
        //   sbdiag: 322/267 16/18 572/520 
        //   gravutil 34/29 2/2 61/56
        //   checkit 556/451 23/25 984/902
        // Noname w/ gravis gamestick
        //   sbdiag: 256/214 7/6 495/435
        //   gravutil 28/23 1/1 53/47
        //   checkit 355/284 6/5 675/585
        pwm_set_wrap(0, 2000 + ((uint16_t)joystate_struct.joy1_x << 6));
        pwm_set_wrap(1, 2000 + ((uint16_t)joystate_struct.joy1_y << 6));
        pwm_set_wrap(2, 2000 + ((uint16_t)joystate_struct.joy2_x << 6));
        pwm_set_wrap(3, 2000 + ((uint16_t)joystate_struct.joy2_y << 6));
        // Convince PWM to run as one-shot by immediately setting wrap to 0. This will take effect once the wrap
        // times set above hit, so after wrapping the counter value will stay at 0 instead of counting again
        pwm_set_wrap(0, 0);
        pwm_set_wrap(1, 0);
        pwm_set_wrap(2, 0);
        pwm_set_wrap(3, 0);
        return;
    } else // if follows down below
#endif // USB_JOYSTICK
#ifdef USB_MOUSE
    if ((port & ~7) == settings.Mouse.basePort) {
        ug_iow_verdict(IO_WAIT);      // leave some time for UART logic emualtion
        uartemu_write(port & 7, iow_read & 0xFF);
    } else // if follows down below
#endif // USB_MOUSE
#ifdef NE2000
    if((port & ~0x1F) == settings.NE2K.basePort) {
        ug_iow_verdict(IO_WAIT);
        PG_NE2000_Write(port & 0x1f, iow_read & 0xFF);        
    } else // if follows down below
#endif
#ifdef SOUND_CMS
    if ((port & 0x3f0) == settings.CMS.basePort) {
        ug_iow_verdict(IO_END);
        switch (port & 0xf) {
        // SAA data/address ports
        case 0x0:
        case 0x1:
        case 0x2:
        case 0x3:
            cms_buffer.cmds[cms_buffer.head++] = {
                port,
                (uint8_t)(iow_read & 0xFF)
            };
            break;
        // CMS autodetect ports
        case 0x6:
        case 0x7:
            cms_detect = iow_read & 0xFF;
            break;
        }
        return;
    } else
#endif // SOUND_CMS
#ifdef SOUND_MPU
    if ((port & 0x3fe) == settings.MPU.basePort) {
        switch (port & 0xf) {
        case 0:
            ug_iow_verdict(IO_WAIT);
            // printf("MPU IOW: port: %x value: %x\n", port, iow_read & 0xFF);
            MPU401_WriteData(iow_read & 0xFF, true);
            gpio_xor_mask(LED_PIN);
            break;
        case 1:
            ug_iow_verdict(IO_WAIT);
            MPU401_WriteCommand(iow_read & 0xFF, true);
            // printf("MPU IOW: port: %x value: %x\n", port, iow_read & 0xFF);
            // __dsb();
            break;
        }
    } else
#endif // SOUND_MPU
#ifdef SOUND_ULTRAGS
config_iow:
#endif
#ifdef UG_CONFIG_TRACE
    if(port==CONTROL_PORT) ug_trace_write=(uint8_t)iow_read;
#endif
    // PicoGUS control
    if (port == CONTROL_PORT) {
        ug_iow_verdict(IO_WAIT);
        // printf("iow control port: %x %d\n", iow_read & 0xff, control_active);
        if ((iow_read & 0xFF) == 0xCC) {
            // printf("activate ");
            control_active = true;
        } else if (control_active) {
            select_picogus(iow_read & 0xFF);
        }
    } else if (port == DATA_PORT_LOW) {
        ug_iow_verdict(IO_END);
        if (control_active) {
            write_picogus_low(iow_read & 0xFF);
        }
        // Fast write - return early as we've already written 0x0u to the PIO
        return;
    } else if (port == DATA_PORT_HIGH) {
        // printf("iow data port: %x\n", iow_read & 0xff);
        ug_iow_verdict(IO_WAIT);
        if (control_active) {
            write_picogus_high(iow_read & 0xFF);
#ifdef UG_PICOW_NE2000
            // Only a CONFIG high write can change ports. Publish the map
            // before releasing the cycle and admitting the next access.
            if (!ug_handshake_sync_ports(settings.UltraGS.basePort,settings.UltraGS.bulkAlias,ug_config_aliases(&ug_cfg))) return;
#endif
        }
    }
    // Fallthrough if no match, or for slow write, reset PIO
    ug_iow_verdict(IO_END);
#ifdef UG_CONFIG_CATALOG_FAST
    // After the write is acknowledged: the next capture is handled only
    // after this returns, so it observes the refreshed scalar either way.
    if(port>=CONTROL_PORT && port<=DATA_PORT_HIGH) ug_prepare_config_scalar();
#endif

}

__force_inline void handle_iow(void) {
    uint32_t word=pio_sm_get(pio0,IOW_PIO_SM);
#ifdef UG_ISA_EARLY_READ
    uint32_t data=pio_sm_get_blocking(pio0,IOW_PIO_SM);
    uint16_t port=ug_handshake_port(IOW_PIO_SM,word);
    bool owned=ug_handshake_native(IOW_PIO_SM,word);
    ug_handshake_capture(IOW_PIO_SM,port,owned);
    if(!owned && port!=UG_OPL_PORT && port!=UG_OPL_PORT+1 && (port<CONTROL_PORT || port>DATA_PORT_HIGH)) { ug_iow_verdict(IO_END);return; }
    word=((uint32_t)port<<8)|ug_handshake_data(data);
#elif defined(UG_ISA_PM)
    // pm_iow word: D<<24 | A8..A15<<16 | A0..A7<<8. Rebuild the PicoGUS
    // layout (A0..A9 << 8 | D) and drop DMA cycles (/AEN low) at once.
    if(!gpio_get(PM1_PIN_AEN)) { ISA_PIO_PUT(pio0,IOW_PIO_SM,IO_END); return; }
    word=(((word>>8)&0x3FFu)<<8)|(word>>24);
#endif
#ifdef UG_ISA_POSTED
    ug_posted_write(word,apply_iow);
#else
    apply_iow(word);
#endif
}
#ifdef UG_ISA_POSTED
static bool posted_owns(uint16_t port,const uint32_t *words,unsigned n) {
    Settings defaults; getDefaultSettings(&defaults);
    posted_config_index=0; posted_config_active=true;
    return ug_config_preview_fence(&ug_cfg,control_active,ug_minimal_idle(),ug_minimal_gs_idle(),&defaults,port,words,n,&posted_config_fence);
}
static void posted_apply(uint32_t word) {
    apply_iow(word); posted_config_index++;
}
static uint8_t posted_read(uint16_t port) {
    if(port==CONTROL_PORT) return sel_reg;
    if(port==DATA_PORT_LOW) return read_picogus_low();
    if(port==DATA_PORT_HIGH) return read_picogus_high();
    return ug_minimal_read(port);
}
#endif

#ifdef UG_ISA_EARLY_READ
static uint16_t ug_ior_port;
static bool ug_ior_pending,ug_ior_owned,ug_ior_service;
__force_inline void prepare_ior(void) {
    uint32_t capture = pio_sm_get(pio0, IOR_PIO_SM);
    ug_ior_port=ug_handshake_port(IOR_PIO_SM,capture);
    // IOR captures only address/ownership. Do not wait for a write-data
    // mux capture before asserting CONFIG wait.
    ug_ior_owned=ug_handshake_native(IOR_PIO_SM,capture);
    ug_ior_service=ug_handshake_capture(IOR_PIO_SM,ug_ior_port,ug_ior_owned);
    ug_led_diag_read(ug_ior_port);
#ifdef UG_CONFIG_TRACE
    if(ug_ior_port>=CONTROL_PORT && ug_ior_port<=DATA_PORT_HIGH) {
        uint32_t pins=gpio_get_all();
        if(ug_trace_reads!=255) ++ug_trace_reads;
        ug_trace_flags=(ug_ior_owned?1:0)|(!(pins&(1u<<5))?2:0)|
            (((pins>>6)&1023u)==ug_ior_port?4:0)|(ug_ior_service?8:0)|
            (control_active?16:0)|(ug_handshake_failed()?32:0)|
            ((ug_ior_port-CONTROL_PORT)<<6);
    }
#endif
    ug_ior_pending=true;
}
#endif
__force_inline void handle_ior(void) {
    uint8_t x;
#ifdef UG_ISA_EARLY_READ
    if(!ug_ior_pending) prepare_ior();
    uint16_t port=ug_ior_port;
    bool native_capture=ug_ior_owned;
    ug_ior_pending=false;
    // A CONFIG reply can consume FWSTRING/catalogue bytes. An expired read
    // must not call that handler and silently advance an unseen byte.
    if((!ug_ior_service || (!native_capture && !ug_handshake_read_active())) && (native_capture || (port>=CONTROL_PORT && port<=DATA_PORT_HIGH))) {
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_END);return;
    }
#elif defined(UG_ISA_COMPAT_READ)
    uint32_t capture=pio_sm_get(pio0,IOR_PIO_SM);
    bool native_capture=ug_handshake_native(IOR_PIO_SM,capture);
    uint16_t port=ug_handshake_port(IOR_PIO_SM,capture);
    // Retain the stale-cycle check without the shared frontend's capture,
    // recheck and forced-EXEC machinery. Never consume an ended CONFIG/GS
    // read, or reply after the address has changed to another device.
    if(!native_capture) {
        uint32_t pins=gpio_get_all();
        if((pins&((1023u<<6)|(1u<<5)))!=((uint32_t)port<<6)) {
            pio_sm_put(pio0,IOR_PIO_SM,IO_END);return;
        }
    }
#elif defined(UG_ISA_PM)
    // pm_ior word: A8..A15<<24 | A0..A7<<16; only A0..A9 are decoded.
    uint16_t port = (pio_sm_get(pio0, IOR_PIO_SM) >> 16) & 0x3FF;
    if(!gpio_get(PM1_PIN_AEN)) { ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_END); return; }
#else
    uint16_t port = pio_sm_get(pio0, IOR_PIO_SM) & 0x3FF;
#endif
#ifdef UG_ISA_POSTED
    ug_posted_read(port,posted_owns,posted_apply,posted_read,ug_minimal_transport_fault);
    posted_config_active=false;
    return;
#endif
#ifdef SOUND_ULTRAGS
    // GS STATUS: the PIO already holds IOCHRDY for 00BBh while GS aliases
    // are on; still avoid the general decoder and its atomic statistics
    // update before the data word. The live-address check above rejects
    // ended/foreign reads for the (aliases-off) software path.
#ifdef UG_GS_STATUS_FAST
    if (port == 0xbb && ug_config_aliases(&ug_cfg)) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
#if defined(__arm__)
        __asm__ volatile(".global ug_gs_fast_begin\nug_gs_fast_begin:" ::: "memory");
#endif
        const uint8_t value = ug_minimal_peek_gs_status();
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | value);
#if defined(__arm__)
        __asm__ volatile(".global ug_gs_fast_submitted\nug_gs_fast_submitted:" ::: "memory");
#endif
        ug_stat_add(0, 1);
        return;
    }
#endif
    // Avoid the native decoder on the fixed discovery/catalogue path. A
    // late IOCHRDY can lose a consuming read even though its index advances.
    int native_reg=-1;
    if (port >= CONTROL_PORT && port <= DATA_PORT_HIGH) goto config_ior;
    // OPL status 0388h: the PIO owns the 0380h block (early IOCHRDY) while
    // the bulk alias is off; with an alias configured this is a late
    // software hold like CONFIG. The cached byte is refreshed by the alarm
    // and by timer writes, so no timer work precedes the reply.
    if(port==UG_OPL_PORT) {
#ifdef UG_ISA_COMPAT_READ
        ISA_PIO_PUT(pio0,IOR_PIO_SM,native_capture ? ug_compat_read_entry : IO_WAIT);
#else
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_WAIT);
#endif
#if defined(__arm__)
        __asm__ volatile(".global ug_opl_status_fast_begin\nug_opl_status_fast_begin:" ::: "memory");
#endif
        const uint8_t value=ug_opl_status_value;
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IOR_SET_VALUE|value);
#if defined(__arm__)
        __asm__ volatile(".global ug_opl_status_fast_done\nug_opl_status_fast_done:" ::: "memory");
#endif
        return;
    }
#ifdef UG_ISA_EARLY_READ
    // A foreign read may have completed before a later CONFIG write changes
    // the map. Do not consume or drive a retroactively owned native address.
    if (!native_capture) { ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_END); return; }
#ifdef UG_PICOW_NE2000
    if ((port & ~31u) == settings.NE2K.basePort) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | sf_net_read(port & 31));
        return;
    }
#endif
#elif defined(UG_ISA_COMPAT_READ)
    // Preserve the prior read's immutable map. Low GS aliases still use the
    // original software decode; no surrounding legacy ports are claimed.
    if(port>=0x200 && !native_capture) { ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_END);return; }
#endif
    native_reg=ug_native_reg(port);
    if (native_reg>=0) {
#ifdef UG_ISA_COMPAT_READ
        // PIO-owned reads (BASE/ALIAS/GS block) jump straight to the data
        // tail; a software-owned capture gets the same entry via IO_WAIT.
        ISA_PIO_PUT(pio0,IOR_PIO_SM,native_capture ? ug_compat_read_entry : IO_WAIT);
#else
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_WAIT);
#endif
#ifdef UG_CONFIG_PROBE
        if(native_reg>=0x1c && native_reg<=0x1f) {
            ISA_PIO_PUT(pio0,IOR_PIO_SM,IOR_SET_VALUE|ug_config_probe_read(&config_probe,native_reg));
            return;
        }
#endif
#ifdef UG_CONFIG_TRACE
        if(native_reg>=0x1c && native_reg<=0x1f) {
            uint8_t value=native_reg==0x1c?sel_reg:native_reg==0x1d?ug_trace_write:
                native_reg==0x1e?ug_trace_reads:ug_trace_flags;
            ISA_PIO_PUT(pio0,IOR_PIO_SM,IOR_SET_VALUE|value);return;
        }
#endif
        uint8_t value=native_reg==1?ug_minimal_read_status():
                      native_reg==3?ug_minimal_read_response():ug_minimal_read_decoded(native_reg);
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IOR_SET_VALUE|value); return;
    }
#endif
#if defined(SOUND_GUS)
    if ((port >> 4 | 0x10) == gus_port_test) {
        // Tell PIO to wait for data
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | read_gus(port - settings.GUS.basePort));
        // gpio_xor_mask(LED_PIN);
    } else // if follows down below
#endif
#if defined(SOUND_SB)
#ifdef SOUND_WSS
    if ((port >> 4) == wss_port_test) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        switch (port & 0xf) {
        case 0: // interface register
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | wss_config);
            break;
        case 1 ... 2:
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | 0xff);
            break;
        case 3: // chip ID register
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | 0x04);
            break;
        default:
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | ad1848_read(port & 0x3));
            break;
        }
    } else // if follows down below
#else
    if ((port >> 4) == sb_port_test) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        switch (port - settings.SB.basePort) {
        case 0x0:
        case 0x8: // OPL bank 1 status
            // Timer state is maintained on Core 0 (carve-out handles timer regs immediately),
            // so OPL_Pico_PortRead never needs to wait for the cmd buffer to drain.
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | OPL_Pico_PortRead(OPL_REGISTER_PORT));
            break;
        case 0x2: // OPL3 bank 2 status
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | OPL_Pico_PortRead(OPL_REGISTER_PORT_OPL3));
            break;
        default:
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | sbdsp_read(port & 0xF));
            break;
        }
    } else // if follows down below
#endif // SOUND_WSS
#endif
#if defined(CDROM)
    if ((port >> 4) == cdrom_port_test) {
    // if ((port >> 4) == 0x23) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | MKE_READ(port));
        // putchar('r');
    } else // if follows down below
#endif
#if defined(SOUND_OPL)
    if (port == settings.SB.oplBasePort) {
        // Tell PIO to wait for data
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        // Timer state is maintained on Core 0 (carve-out handles timer regs immediately),
        // so OPL_Pico_PortRead never needs to wait for the cmd buffer to drain.
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | OPL_Pico_PortRead(OPL_REGISTER_PORT));
    } else if (port == settings.SB.oplBasePort + 2) {
        // OPL3 bank 2 status port — returns same status as bank 1 (OPL3 detection)
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | OPL_Pico_PortRead(OPL_REGISTER_PORT_OPL3));
    } else // if follows down below
#endif
#if defined(SOUND_MPU)
    if (port == settings.MPU.basePort) {
        // Tell PIO to wait for data
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        // printf("MPU IOR: port: %x value: %x\n", port, value);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | MPU401_ReadData());
    } else if (port == settings.MPU.basePort + 1) {
        // Tell PIO to wait for data
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        // printf("MPU IOR: port: %x value: %x\n", port, value);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | MPU401_ReadStatus());
    } else // if follows down below
#endif
#ifdef NE2000
    if((port & ~0x1F) == settings.NE2K.basePort) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | PG_NE2000_Read(port & 0x1f));
        return;
    }
#endif
#ifdef USB_JOYSTICK
    if (port == settings.Joy.basePort) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        uint8_t value =
            // Proportional bits: 1 if counter is still counting, 0 otherwise
            (bool)pwm_get_counter(0) |
            ((bool)pwm_get_counter(1) << 1) |
            ((bool)pwm_get_counter(2) << 2) |
            ((bool)pwm_get_counter(3) << 3) |
            joystate_struct.button_mask;
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | value);
    } else // if follows down below
#endif // USB_JOYSTICK
#ifdef USB_MOUSE
    if ((port & ~7) == settings.Mouse.basePort) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | uartemu_read(port & 7));
        return;
    } else // if follows down below
#endif // USB_MOUSE
#if defined(SOUND_CMS)
    if ((port & 0x3f0) == settings.CMS.basePort) {
        switch (port & 0xf) {
        // CMS autodetect ports
        case 0x4:
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | 0x7F);
            return;
        case 0xa:
        case 0xb:
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | cms_detect);
            return;
        default:
            ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_END);
            return;
        }
    } else
#endif // SOUND_CMS
#ifdef SOUND_ULTRAGS
config_ior:
#endif
#ifdef UG_CONFIG_CATALOG_FAST
    if(ug_scalar_valid && (port==DATA_PORT_HIGH || port==DATA_PORT_LOW)) {
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_WAIT);
#if defined(__arm__)
        __asm__ volatile(".global ug_scalar_fast_begin\nug_scalar_fast_begin:" ::: "memory");
#endif
        const uint8_t value=ug_scalar_reply[port&1];
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IOR_SET_VALUE|value);
#if defined(__arm__)
        __asm__ volatile(".global ug_scalar_fast_done\nug_scalar_fast_done:" ::: "memory");
#endif
        return;
    }
    if(port==DATA_PORT_HIGH && sel_reg==CMD_FWSTRING) {
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IO_WAIT);
#if defined(__arm__)
        __asm__ volatile(".global ug_fwstring_fast_begin\nug_fwstring_fast_begin:" ::: "memory");
#endif
        const uint32_t index=cur_read;
        const uint8_t value=firmware_string[index];
        ISA_PIO_PUT(pio0,IOR_PIO_SM,IOR_SET_VALUE|value);
#if defined(__arm__)
        __asm__ volatile(".global ug_fwstring_fast_submitted\nug_fwstring_fast_submitted:" ::: "memory");
#endif
        cur_read=value?index+1:0;
#if defined(__arm__)
        __asm__ volatile(".global ug_fwstring_fast_done\nug_fwstring_fast_done:" ::: "memory");
#endif
        return;
    }
    // The COMPAT live-cycle/address check above must precede this branch.
    // Only the core0-owned immutable catalogue snapshot is eligible. Keep
    // live RESULT/aliases and every other selector on the existing path.
    if (port == DATA_PORT_HIGH && sel_reg == CMD_FW_CATALOG) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
#if defined(__arm__)
        __asm__ volatile(".global ug_catalog_fast_begin\nug_catalog_fast_begin:" ::: "memory");
#endif
        const uint16_t index = ug_cfg.index;
        const uint8_t value = index < sizeof(ug_cfg.snapshot) ? ug_cfg.snapshot[index] : 255;
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | value);
        // Once submitted, advance exactly once even if IOR rises meanwhile.
        // Do not turn an ended-cycle check after delivery into a duplicate.
#if defined(__arm__)
        __asm__ volatile(".global ug_catalog_fast_submitted\nug_catalog_fast_submitted:" ::: "memory");
#else
        __asm__ volatile("" ::: "memory");
#endif
        if (index < sizeof(ug_cfg.snapshot)) ug_cfg.index = index + 1;
#if defined(__arm__)
        __asm__ volatile(".global ug_catalog_fast_done\nug_catalog_fast_done:" ::: "memory");
#endif
        return;
    }
#endif
    if (port == CONTROL_PORT) {
        // Tell PIO to wait for data
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | sel_reg);
    } else if (port == DATA_PORT_LOW) {
        // Tell PIO to wait for data
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | read_picogus_low());
    } else if (port == DATA_PORT_HIGH) {
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_WAIT);
#ifdef UG_CONFIG_PROBE
        uint8_t value=read_picogus_high();
        // Only this volatile GPIO load precedes the data FIFO store.
        // Counters/metadata are updated after submission, never before it.
#if defined(__arm__)
        asm volatile(".global ug_config_probe_sample\nug_config_probe_sample:" ::: "memory");
#endif
        uint32_t before_data=gpio_get_all();
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | value);
#if defined(__arm__)
        asm volatile(".global ug_config_probe_submitted\nug_config_probe_submitted:" ::: "memory");
#endif
        if(sel_reg==CMD_FW_CATALOG) ug_config_probe_record(&config_probe,ug_cfg.index,value,before_data);
#else
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IOR_SET_VALUE | read_picogus_high());
#endif
    } else {
        // Reset PIO
#ifdef UG_ISA_COMPAT_READ
        ISA_PIO_PUT(pio0, IOR_PIO_SM, native_capture ? ug_compat_read_restart : IO_END);
#else
        ISA_PIO_PUT(pio0, IOR_PIO_SM, IO_END);
#endif
    }
#ifdef UG_ISA_COMPAT_READ
    // Keep LED bookkeeping after the two FIFO stores on CONFIG reads.
    ug_led_diag_read(port);
#endif
}

#ifdef USE_IRQ
void io_isr(void) {
    // Prioritize handling of ior because we need to react faster for IOCHRDY
    if (__builtin_expect(!!(pio0->ints1 & (1 << IOR_PIO_SM)), true)) {
        handle_ior();
    } else {
        handle_iow();
    }
}
#endif

void err_blink(void) {
    for (;;) {
        //gpio_xor_mask(LED_PIN);//need to abscrat  led functions out to handle chipdown vs  picow
        busy_wait_ms(100);
    }
}

constexpr uint32_t rp2_clock = RP2_CLOCK_SPEED;
#if defined(UG_BOARD_PICOMEM1) && defined(UG_PSRAM_SCK_MHZ)
// Shared PSRAM/SD SPI trace: GUS follows the UltraGS SCK profile (100 or 50 MHz).
constexpr float psram_clkdiv = (float)rp2_clock / (UG_PSRAM_SCK_MHZ * 2000.0);
#else
constexpr float psram_clkdiv = (float)rp2_clock / 200000.0;
#endif
constexpr float pwm_clkdiv = (float)rp2_clock / 22727.27;
constexpr float iow_clkdiv = (float)rp2_clock / 183000.0;

constexpr uint32_t iow_rxempty = 1u << (PIO_FSTAT_RXEMPTY_LSB + IOW_PIO_SM);
__force_inline bool iow_has_data() {
    return !(pio0->fstat & iow_rxempty);
}

constexpr uint32_t ior_rxempty = 1u << (PIO_FSTAT_RXEMPTY_LSB + IOR_PIO_SM);
__force_inline bool ior_has_data() {
    return !(pio0->fstat & ior_rxempty);
}

#if AUDIO_CALLBACK_CORE0
static constexpr uint32_t clocks_per_sample_minus_one = (RP2_CLOCK_SPEED * 1000u / 44100) - 1;
static constexpr uint pwm_slice_num = 4; // slices 0-3 are taken by USB joystick support
#endif

#include "hardware/structs/xip_ctrl.h"
int main()
{
#ifdef UG_BOARD_PICOMEM1
    // First thing, before clocks and the 250 ms settle: IRQ released, and
    // the SD card deselected on the SPI bus it shares with the PSRAM.
    gpio_init(PM1_PIN_IRQ); gpio_put(PM1_PIN_IRQ,1); gpio_set_dir(PM1_PIN_IRQ,GPIO_OUT);
    gpio_init(PM1_PIN_SD_CS); gpio_put(PM1_PIN_SD_CS,1); gpio_set_dir(PM1_PIN_SD_CS,GPIO_OUT);
    // Bus control pads idle before the PIO owns them: no WAIT, address mux on.
    gpio_init(PM1_PIN_IOCHRDY); gpio_put(PM1_PIN_IOCHRDY,0); gpio_set_dir(PM1_PIN_IOCHRDY,GPIO_OUT);
    gpio_init(PM1_PIN_AS); gpio_put(PM1_PIN_AS,0); gpio_set_dir(PM1_PIN_AS,GPIO_OUT);
    gpio_init(PM1_PIN_RD); gpio_put(PM1_PIN_RD,1); gpio_set_dir(PM1_PIN_RD,GPIO_OUT);
#endif
    busy_wait_ms(250);
    overclock_370mhz();
#ifdef ASYNC_UART
    stdio_async_uart_init_full(UART_ID, BAUD_RATE, UART_TX_PIN, UART_RX_PIN);
#else
    stdio_init_all();
#endif
    DBG_PUTS(firmware_string);
    io_rw_32 *reset_reason = (io_rw_32 *) (VREG_AND_CHIP_RESET_BASE + VREG_AND_CHIP_RESET_CHIP_RESET_OFFSET);
    if (*reset_reason & VREG_AND_CHIP_RESET_CHIP_RESET_HAD_POR_BITS) {
        DBG_PUTS("I was reset due to power on reset or brownout detection.");
    } else if (*reset_reason & VREG_AND_CHIP_RESET_CHIP_RESET_HAD_RUN_BITS) {
        DBG_PUTS("I was reset due to the RUN pin (either manually or due to ISA RESET signal)");
    } else if(*reset_reason & VREG_AND_CHIP_RESET_CHIP_RESET_HAD_PSM_RESTART_BITS) {
        DBG_PUTS("I was reset due the debug port");
    }

    // Load settings from flash
    loadSettings(&settings, true /* migrate */);
    ug_runtime_init(&settings, ACTIVE_MODE);
#ifdef SOUND_ULTRAGS
    ug_storage_main_volume(settings.Volume.mainVol);
    ug_opl_volume(settings.Volume.oplVol);
    ug_minimal_init();
#endif
#ifdef UG_PICOW_NE2000
    // Executable code stays in SRAM. Core 1 reads the CYW43 firmware from flash.
    sf_net_init(&settings);
#else
    hw_clear_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_EN_BITS);
#endif

#if defined(UG_BOARD_PICOMEM1) || defined(UG_PICOW_NE2000)
    // Pico W on PicoMEM: GP25/GP29 belong to the CYW43, so no ADC probe and
    // no LED. The board is fixed at compile time.
#ifdef UG_PICOW_NE2000
    DBG_PUTS("Running on PicoGUS with Pico W");
#else
    DBG_PUTS("Running on PicoMEM 1.x");
#endif
    LED_PIN = 0;
    BOARD_TYPE = PICO_BASED;
#else
    // Determine board type. GPIO 29 is grounded on PicoGUS v2.0, and on a Pico, it's VSYS/3 (~1.666V)
    // GPIO 25 must be high to read GPIO 29 on the Pico W
    gpio_init(25);
    gpio_set_dir(25, GPIO_OUT);
    gpio_put(25, 1);
    adc_init();
    adc_gpio_init(29);
    // Select ADC input 3 (GPIO29)
    adc_select_input(3);
    // Read several times to let ADC stabilize
    adc_read(); adc_read(); adc_read(); adc_read(); adc_read();
    uint16_t result = adc_read();
    DBG_PRINTF("ADC value: 0x%03x... ", result);
    gpio_put(25, 0);
    gpio_deinit(25);

    if (result > 0x100) {
        DBG_PUTS("Running on Pico-based board (PicoGUS v1.1+, PicoGUS Femto)");
        // On Pico-based board (PicoGUS v1.1+, PicoGUS Femto)
#ifndef PICOW        
        LED_PIN = 1 << PICO_DEFAULT_LED_PIN;
        gpio_init(PICO_DEFAULT_LED_PIN);
        gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
#endif
        BOARD_TYPE = PICO_BASED;
    } else {
        // On chipdown board (PicoGUS v2.0)
        DBG_PUTS("Running on PicoGUS v2.0");
        LED_PIN = 1 << 23;
        gpio_init(23);
        gpio_set_dir(23, GPIO_OUT);
        BOARD_TYPE = PICOGUS_2;
    }
    gpio_set_mask(LED_PIN);
#endif
#ifdef SOUND_ULTRAGS
    ug_led_diag_init(BOARD_TYPE==PICO_BASED);
#endif

    if (BOARD_TYPE == PICOGUS_2) {
        // Create new interface to M62429 digital volume control
        m62429 = new M62429();
        // Data pin = GPIO24, data pin = GPIO25
#ifdef M62429_PIO
#ifdef SOUND_ULTRAGS
        if (ug_hw_claim_m62429(pio1)) panic("M62429 SM0 unavailable");
        m62429->begin(24, 25, pio1, UG_M62429_SM);
#else
        m62429->begin(24, 25, pio1, -1);
#endif
#else
        m62429->begin(24, 25);
        // Initial volume is set in processSettings()
#endif // M62429_PIO
    }

#ifndef UG_BOARD_PICOMEM1
    gpio_init(IRQ_PIN);
    gpio_set_dir(IRQ_PIN, GPIO_OUT);
    gpio_set_drive_strength(IRQ_PIN, GPIO_DRIVE_STRENGTH_12MA);
#endif

#ifdef SOUND_MPU
    DBG_PUTS("Initing MIDI UART...");
    uart_init(UART_ID, 31250);
    uart_set_translate_crlf(UART_ID, false);
    uart_set_format(UART_ID, 8, 1, UART_PARITY_NONE);
    if (BOARD_TYPE == PICO_BASED) {
        // Original hardware drives MIDI directly from RP2040. Newer HW uses an open drain inverter
        // PicoGUS v1.2 also uses an open drain but we can't detect that particular board
        gpio_set_drive_strength(UART_TX_PIN, GPIO_DRIVE_STRENGTH_12MA);
    }
    gpio_set_function(UART_TX_PIN, GPIO_FUNC_UART);
#endif // SOUND_MPU

#ifdef PSRAM_CORE0
#ifdef PSRAM
    DBG_PUTS("Initing PSRAM...");
    // Try different PSRAM strategies
    if (BOARD_TYPE == PICOGUS_2) {
        psram_spi = psram_spi_init_clkdiv(pio1, -1, psram_clkdiv /* clkdiv */, false /* fudge */);
#if TEST_PSRAM
        // Only bother to test every 97th address
        if (test_psram(&psram_spi, 97) == 1) {
            DBG_PRINTF("Default PSRAM strategy of no fudge not working, switching to fudge\n");
            psram_spi_uninit(psram_spi, false /* fudge */);
            psram_spi = psram_spi_init_clkdiv(pio1, -1, psram_clkdiv /* clkdiv */, true /* fudge */);
            if (test_psram(&psram_spi, 97) == 1) { 
                ERR_PUTS("Error: No PSRAM strategies found to work!");
                err_blink();
            }
        }
#endif // TEST_PSRAM
    } else {
        psram_spi = psram_spi_init_clkdiv(pio1, -1, psram_clkdiv /* clkdiv */, true /* fudge */);
#if TEST_PSRAM
        if (test_psram(&psram_spi, 97) == 1) {
            psram_spi_uninit(psram_spi, true /* fudge */);
            psram_spi = psram_spi_init_clkdiv(pio1, -1, psram_clkdiv /* clkdiv */, false /* fudge */);
            if (test_psram(&psram_spi, 97) == 1) { 
                ERR_PUTS("Error: No PSRAM strategies found to work!");
                err_blink();
            }
        }
#endif // TEST_PSRAM
    }
#endif // PSRAM
#endif // PSRAM_CORE0


#ifdef SOUND_SB
#ifdef SOUND_WSS
    DBG_PUTS("Initializing WSS AD1848");
#else
    DBG_PUTS("Initializing SoundBlaster DSP");
#endif
    // init actually happens on core 1 in play_adlib()
#endif // SOUND_SB
#ifdef SOUND_OPL
    DBG_PUTS("Creating OPL");
    OPL_Pico_Init(0);
    multicore_launch_core1(&play_adlib);
#endif

#ifdef CDROM
    cdrom_global_init();
    mke_init();
#endif

#ifdef SOUND_GUS
    DBG_PUTS("Creating GUS");
    GUS_OnReset();
    multicore_launch_core1(&play_gus);
#endif // SOUND_GUS

#ifdef SOUND_MPU
#ifdef MPU_ONLY
    multicore_launch_core1(&play_mpu);
#endif // MPU_ONLY
#endif // SOUND_MPU

#if (SOUND_TANDY || SOUND_CMS)
    DBG_PUTS("Creating psgsound");
    multicore_launch_core1(&play_psg);
#endif // (SOUND_TANDY || SOUND_CMS)

#ifdef NE2000
extern void PIC_ActivateIRQ(void);
extern void PIC_DeActivateIRQ(void);

    DBG_PUTS("Creating NE2000");
    multicore_launch_core1(&play_ne2000);
#endif

#ifdef USB_JOYSTICK
    // Init joystick as centered with no buttons pressed
    joystate_struct = {127, 127, 127, 127, 0xf};
    DBG_PUTS("Config joystick PWM");
    pwm_config pwm_c = pwm_get_default_config();
    // TODO better calibrate this
    pwm_config_set_clkdiv(&pwm_c, pwm_clkdiv);
    // Start the PWM off constantly looping at 0
    pwm_config_set_wrap(&pwm_c, 0);
    pwm_init(0, &pwm_c, true);
    pwm_init(1, &pwm_c, true);
    pwm_init(2, &pwm_c, true);
    pwm_init(3, &pwm_c, true);
#endif // USB_JOYSTICK
#ifdef USB_MOUSE
    DBG_PUTS("Config USB Mouse emulation");
    uartemu_init(0);
    sermouse_init(settings.Mouse.protocol, settings.Mouse.reportRate, settings.Mouse.sensitivity);
    sermouse_attach_uart();
#endif // USB_MOUSE
#ifdef USB_ONLY
    multicore_launch_core1(&play_usb);
#endif // USBONLY

#if defined(SOUND_ULTRAGS) && !defined(UG_BOARD_PICOMEM1)
    gpio_init(21); gpio_put(21,0); gpio_set_dir(21,GPIO_OUT);
    /* Launch after core0 finishes the PIO program registry below. */
#endif

#ifdef UG_BOARD_PICOMEM1
    // The multiplexer needs no ADS latch dance: RD=1/AS=0 (idle) is applied
    // by ug_pm_isa_init() together with IOCHRDY off. Only drop pulls here.
    for(int i=PM1_PIN_AD0; i<PM1_PIN_AD0+12; ++i) gpio_disable_pulls(i);
    gpio_disable_pulls(PM1_PIN_AEN);
#else
    for(int i=AD0_PIN; i<(AD0_PIN + 10); ++i) {
        gpio_disable_pulls(i);
    }
    gpio_disable_pulls(IOW_PIN);
    gpio_disable_pulls(IOR_PIN);
    gpio_pull_down(IOCHRDY_PIN);
    gpio_set_dir(IOCHRDY_PIN, GPIO_OUT);

    DBG_PUTS("Enabling bus transceivers...");
    // waggle ADS to set BUSOE latch
    gpio_init(ADS_PIN);
    gpio_set_dir(ADS_PIN, GPIO_OUT);
    gpio_put(ADS_PIN, 1);
    busy_wait_ms(10);
    gpio_put(ADS_PIN, 0);

    DBG_PUTS("Starting ISA bus PIO...");
    // gpio_set_drive_strength(ADS_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_slew_rate(ADS_PIN, GPIO_SLEW_RATE_FAST);
#endif

#ifdef UG_ISA_EARLY_READ
    static_assert(sizeof(ug_handshake_ior_program_instructions)==64,"shared ISA program must fit32 words");
    hard_assert(pio_can_add_program(pio0,&ug_handshake_ior_program));
    uint ior_offset=pio_add_program(pio0,&ug_handshake_ior_program);
    pio_sm_claim(pio0,IOW_PIO_SM);pio_sm_claim(pio0,IOR_PIO_SM);
    for(unsigned pin=6;pin<=15;pin++) pio_gpio_init(pio0,pin);
    pio_gpio_init(pio0,26);pio_gpio_init(pio0,27);
    pio_sm_set_consecutive_pindirs(pio0,0,4,12,false);
    pio_sm_set_consecutive_pindirs(pio0,0,26,2,true);
    pio_sm_set_pins_with_mask(pio0,0,0,3u<<26);
    // Speed classification without shortening the known-working ADS interval.
    // Round the half-divider UP in PIO 16.8 units:16 setup clocks
    // must not become shorter than the quantized GUS8-clock interval.
    constexpr uint32_t ug_isa_div256=((uint32_t)(iow_clkdiv*256.0f)+1u)/2u;
    constexpr float ug_isa_clkdiv=(ug_isa_div256<256u?256u:ug_isa_div256)/256.0f;
    ug_handshake_sm_init(pio0,IOW_PIO_SM,ior_offset,false,ug_isa_clkdiv);
    ug_handshake_sm_init(pio0,IOR_PIO_SM,ior_offset,true,ug_isa_clkdiv);
    ug_handshake_init(ior_offset,settings.UltraGS.basePort,settings.UltraGS.bulkAlias,ug_config_aliases(&ug_cfg));
    ug_hw_note_program(pio0,ior_offset,ug_handshake_ior_program.length,"ior+iow");
#ifdef UG_ADLIB
    ug_opl_alarm_init();
#endif
    ug_led_diag_stage(UG_LED_WAIT_CORE1);
    multicore_launch_core1(&play_ultrags);
    while(!ug_handshake_guard_ready()) tight_loop_contents();
    pio_set_sm_mask_enabled(pio0,3u,true);
    ug_led_diag_stage(UG_LED_RUNNING);
#elif defined(UG_ISA_PM)
    // PicoMEM three-phase bus: 13 + 15 words on pio0, SM0 = IOW, SM1 = IOR.
    // Integer divider 2 (185 MHz at 370 MHz): even PIO clocks, so every mux
    // phase gets the same settle time (see pm_isa.pio).
    constexpr float pm_isa_clkdiv=2.0f;
    unsigned pm_iow_offset,pm_ior_offset;
    ug_pm_isa_init(pm_isa_clkdiv,&pm_iow_offset,&pm_ior_offset);
#ifdef UG_ADLIB
    ug_opl_alarm_init();
#endif
#ifdef SOUND_ULTRAGS
    ug_led_diag_stage(UG_LED_WAIT_CORE1);
    multicore_launch_core1(&play_ultrags);
    while(!ug_handshake_guard_ready()) tight_loop_contents();
#else
    // GUS / AdLib started core 1 above; play_gus()/play_adlib() arm the
    // IOCHRDY fuse there first (independent of core 0, as for UltraGS).
    while(!ug_handshake_guard_ready()) tight_loop_contents();
#endif
    ug_pm_isa_enable();
#ifdef SOUND_ULTRAGS
    ug_led_diag_stage(UG_LED_RUNNING);
#endif
#else
#ifdef SOUND_ULTRAGS
    hard_assert(pio_can_add_program(pio0,&iow_program));
#endif
    uint iow_offset = pio_add_program(pio0, &iow_program);
    pio_sm_claim(pio0, IOW_PIO_SM);
    DBG_PRINTF("iow sm: %u\n", IOW_PIO_SM);

#ifdef SOUND_ULTRAGS
    hard_assert(pio_can_add_program(pio0,&ior_program));
#endif
    uint ior_offset = pio_add_program(pio0, &ior_program);
    pio_sm_claim(pio0, IOR_PIO_SM);
    DBG_PRINTF("ior sm: %u\n", IOR_PIO_SM);

    iow_program_init(pio0, IOW_PIO_SM, iow_offset, iow_clkdiv);
#ifdef UG_ISA_POSTED
    ug_posted_init(iow_offset);
#endif
    ior_program_init(pio0, IOR_PIO_SM, ior_offset);
#ifdef UG_ISA_COMPAT_READ
    static_assert(sizeof(iow_program_instructions)+sizeof(ug_compat_ior_program_instructions)<=64,"compat ISA PIO budget");
    ug_compat_init(ior_offset,settings.UltraGS.basePort,settings.UltraGS.bulkAlias,ug_config_aliases(&ug_cfg));
#endif
#ifdef UG_ADLIB
    ug_opl_alarm_init();
#endif
#ifdef SOUND_ULTRAGS
    ug_hw_note_program(pio0,iow_offset,iow_program.length,"iow");
    ug_hw_note_program(pio0,ior_offset,ior_program.length,"ior");
    ug_led_diag_stage(UG_LED_WAIT_CORE1);
    multicore_launch_core1(&play_ultrags);
#ifdef UG_ISA_COMPAT_READ
    while(!ug_handshake_guard_ready()) tight_loop_contents();
    pio_sm_set_enabled(pio0,IOR_PIO_SM,true);
#endif
    ug_led_diag_stage(UG_LED_RUNNING);
#endif

#endif

#ifdef USE_IRQ
    DBG_PUTS("Enabling IRQ on ISA IOR/IOW events");
    irq_set_enabled(PIO0_IRQ_1, false);
    pio_set_irq1_source_enabled(pio0, pio_get_rx_fifo_not_empty_interrupt_source(IOW_PIO_SM), true);
    pio_set_irq1_source_enabled(pio0, pio_get_rx_fifo_not_empty_interrupt_source(IOR_PIO_SM), true);
    irq_set_priority(PIO0_IRQ_1, PICO_HIGHEST_IRQ_PRIORITY);
    irq_set_exclusive_handler(PIO0_IRQ_1, io_isr);
    irq_set_enabled(PIO0_IRQ_1, true);
#endif

#ifndef UG_LED_DIAG
    gpio_xor_mask(LED_PIN);
#endif

#if AUDIO_CALLBACK_CORE0
    pwm_c = pwm_get_default_config();
    pwm_config_set_wrap(&pwm_c, clocks_per_sample_minus_one);
    pwm_init(pwm_slice_num, &pwm_c, false);
    pwm_set_irq_enabled(pwm_slice_num, true);
    irq_set_exclusive_handler(PWM_IRQ_WRAP, audio_sample_handler);
    irq_set_priority(PWM_IRQ_WRAP, PICO_LOWEST_IRQ_PRIORITY);
    irq_set_enabled(PWM_IRQ_WRAP, true);
    pwm_set_enabled(pwm_slice_num, true);
#endif

    processSettings();

    for (;;) {
#ifdef SOUND_ULTRAGS
        ug_led_diag_main_beat();
#endif
#ifndef USE_IRQ
#ifdef UG_ISA_POSTED
        ug_posted_check(ug_minimal_transport_fault);
        if(ior_has_data()) handle_ior();
        else if(iow_has_data()) handle_iow();
#elif defined(SOUND_ULTRAGS)
        // UG_SHARED_POLL_BEGIN (also extracted by the production-C fixture)
        // Hold a captured CONFIG read before earlier IOW work can postpone
        // IOCHRDY; apply that write before computing the read's value.
#ifdef UG_ISA_EARLY_READ
        if(!ug_ior_pending && ior_has_data()) prepare_ior();
#endif
        // Preserve a captured write before the following read. Native read
        // stretching starts in PIO and no longer depends on ARM priority.
        if (iow_has_data()) handle_iow();
#ifdef UG_ISA_EARLY_READ
        if (ug_ior_pending) handle_ior();
#else
        if (ior_has_data()) handle_ior();
#endif
        // UG_SHARED_POLL_END
#else
        if (iow_has_data()) handle_iow();
        if (ior_has_data()) handle_ior();
#endif
#endif
#ifdef SOUND_ULTRAGS
        ug_minimal_poll_now();
#ifdef UG_ISA_EARLY_READ
    ug_handshake_poll();
#endif
#ifdef UG_PICOW_NE2000
        sf_net_bus_poll();
#endif
#endif
        if (queueReboot && !ug_config_busy(&ug_cfg) && gpio_get(ISA_IOW_PIN) &&
#ifdef UG_ISA_POSTED
            pio_sm_is_rx_fifo_empty(pio0,IOW_PIO_SM)
#else
            pio_sm_is_tx_fifo_empty(pio0,IOW_PIO_SM)
#endif
        ) {
            queueReboot=false;
            watchdog_hw->scratch[3]=settings.startupMode;
            watchdog_reboot(0,0,0);
            for (;;) tight_loop_contents();
        }
#ifdef POLLING_DMA
        process_dma();
#endif
    }
}
