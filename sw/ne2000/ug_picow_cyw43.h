/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "pico.h"
#include "cyw43_configport.h"

#define CYW43_RESOURCE_ATTRIBUTE __in_flash("picow_blob") __attribute__((aligned(4)))
#ifndef PGDEBUG
#define CYW43_PRINTF(...) (void)0
#endif
#include <stdio.h>

void ug_picow_audio_poll(void);
#define CYW43_EVENT_POLL_HOOK ug_picow_audio_poll()
