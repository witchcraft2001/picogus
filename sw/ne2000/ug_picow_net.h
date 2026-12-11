/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "system/flash_settings.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SF_NET_DEFAULT_BASE 0x200
#define SF_NET_DISABLED 0xffff

static inline bool ug_picow_net_base_valid(uint16_t base, uint16_t sound, uint16_t alias) {
    return base == SF_NET_DISABLED ||
           (base >= 0x200 && base <= 0x3e0 && !(base & 31) &&
            base != 0x380 && base != sound && base != alias);
}

void sf_net_init(Settings *settings);
bool sf_net_reset_profile(void);
void sf_net_select(uint8_t selector);
void sf_net_discard_write(uint8_t selector);
void sf_net_cfg_write(Settings *settings, uint8_t selector, uint8_t value);
uint8_t sf_net_scan_read(void);
uint8_t sf_net_status_read(void);
uint8_t sf_net_read(uint8_t port);
void sf_net_write(uint8_t port, uint8_t value);
void sf_net_set_base(uint16_t base);
uint16_t ug_picow_net_base(void);
void sf_net_bus_poll(void);
void ug_picow_radio_poll(void);
void ug_picow_audio_poll(void);

#ifdef __cplusplus
}
#endif
