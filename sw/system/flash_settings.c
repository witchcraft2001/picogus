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
#include <stddef.h>
#include <assert.h>

#include "flash_settings.h"
#include "../include/pg_debug.h"
#include "overclock.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "pico/stdlib.h"

_Static_assert(sizeof(Settings)==156, "Settings v6 ARM ABI size");
_Static_assert(offsetof(Settings,UltraGS)==152, "Settings v5 tail preserved");
static const Settings defaultSettings = {
    .magic = SETTINGS_MAGIC,
    .version = SETTINGS_VERSION,
#ifdef UG_PICOW_NE2000
    .startupMode = 8,
#else
    .startupMode = 1,
#endif
    .Global = {
        .waveTableVolume = 100
    },
    .Joy = {
        .basePort = 0xffff
    },
    .GUS = {
        .basePort = 0x240,
        .audioBuffer = 4,
        .dmaInterval = 0,
        .force44k = false
    },
    .SB = {
        .basePort = 0x220,
        .oplBasePort = 0x388,
        .oplSpeedSensitive = false
    },
    .MPU = {
        .basePort = 0x330,
        .delaySysex = false,
        .fakeAllNotesOff = false
    },
    .CMS = {
        .basePort = 0x220
    },
    .Tandy = {
        .basePort = 0x2c0
    },
    .Mouse = {
        .basePort = 0xffff,
        .protocol = 0,
        .reportRate = 60,
        .sensitivity = 0x100
    },
    .NE2K = {
#ifdef UG_PICOW_NE2000
        .basePort = 0x200,
#else
        .basePort = 0x300,
#endif
    },
    .WiFi = {
        .ssid = {0},
        .password = {0}
    },
    .CD = {
        .basePort = 0x250,
        .autoAdvance = true
    },
    .MMB = {
        // Mindscape Music Board defaults to off because its port is so common
        .basePort = 0xffff
    },
    .Volume = {
        .mainVol = 100,
        .oplVol = 100,
        .sbVol = 90,
        .cdVol = 100,
        .gusVol = 100,
        .psgVol = 80
    },
    .UltraGS = { .basePort = 0x02a0, .bulkAlias = 0xffff },
    .SB16 = {
        .irq = 5,
        .dma = 1,
        .sbType = 6,
        .fixTC = 0,
        .lockMixer = 0
    }
};


#define SETTINGS_SECTOR (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)   //  last sector of a 2M flash (adjust for other flash sizes if needed)

typedef struct {
    size_t offset;  // Offset of field in Settings struct
    size_t size;    // Size of field
} FieldInfo;

typedef struct {
    const FieldInfo* fields;
    size_t count;
} VersionFields;

#define FIELD(name) {offsetof(Settings, name), sizeof(((Settings*)0)->name)}

// table of fields added in each version
// when adding new fields, add them to the appropriate version entry
// index corresponds to version number (index 0 = version 1, etc.)
static const VersionFields versionFieldsTable[] = {
    // version 1
    {NULL, 0},

    // version 2 - added NE2K and WiFi settings
    {(const FieldInfo[]){
        FIELD(NE2K),
        FIELD(WiFi),
    }, 2},

    // version 3 - added CD and MMB settings
    {(const FieldInfo[]){
        FIELD(CD),
        FIELD(MMB),
    }, 2},

    // version 4 - added Volume settings
    {(const FieldInfo[]){
        FIELD(Volume),
    }, 1},

    // version 5 - added SB16 settings
    {(const FieldInfo[]){
        FIELD(SB16),
    }, 1},
    // version 6: persisted Ultra GS ports only
    {(const FieldInfo[]){ FIELD(UltraGS.basePort), FIELD(UltraGS.bulkAlias) }, 2},
};

// Apply default values only to fields introduced after the given version
static void migrateSettings(Settings* settings, uint8_t oldVersion) {
    // Start with the current settings (preserves old values)
    // Then selectively copy new fields from defaults

    // Apply defaults for all versions newer than oldVersion
    for (uint8_t v = oldVersion + 1; v <= SETTINGS_VERSION; v++) {
        size_t versionIndex = v - 1;

        if (versionIndex >= sizeof(versionFieldsTable) / sizeof(VersionFields)) {
            break;
        }

        const VersionFields* vf = &versionFieldsTable[versionIndex];
        if (vf->fields == NULL || vf->count == 0) {
            continue;
        }

        // Copy each new field from defaults
        for (size_t i = 0; i < vf->count; i++) {
            memcpy((uint8_t*)settings + vf->fields[i].offset,
                   (uint8_t*)&defaultSettings + vf->fields[i].offset,
                   vf->fields[i].size);
        }
    }

    // Update version to current
    settings->version = SETTINGS_VERSION;
}

void loadSettings(Settings* settings, bool migrate)
{
    DBG_PRINTF("copying settings to %u from %u with size %u\n", settings, XIP_BASE + SETTINGS_SECTOR, sizeof(Settings));
    memcpy(settings, (void *)(XIP_BASE + SETTINGS_SECTOR), sizeof(Settings));
    /* stdio_flush(); */

    if (settings->magic != SETTINGS_MAGIC || settings->version == 0 || settings->version > SETTINGS_VERSION) {
        // No valid settings found, use defaults
        DBG_PUTS("No valid settings found, using defaults");
        stdio_flush();
        memcpy(settings, &defaultSettings, sizeof(Settings));
        return;
    }

    if (migrate && settings->version < SETTINGS_VERSION) {
        // Older version found - preserve existing fields, apply defaults to new ones
        DBG_PRINTF("Migrating settings from version %d to %d\n", settings->version, SETTINGS_VERSION);
        stdio_flush();
        migrateSettings(settings, settings->version);
    }

    stdio_flush();
}


void saveSettings(const Settings* settings)
{
    uint8_t data[FLASH_PAGE_SIZE] = {0};
    static_assert(sizeof(Settings) < FLASH_PAGE_SIZE, "Settings struct doesn't fit inside one flash page");
    memcpy(data, settings, sizeof(Settings));
    DBG_PRINTF("doing settings save: ");
    // Both cores execute from SRAM. ULTRAGS must also retain the ISA/PIO
    // clock while core1 writes Flash: configuration reads have no early wait.
    // RP2040 ROM flash_exit_xip uses SSI /6 (61.7MHz at 370MHz); boot2 on
    // picogus2 restores /4 (92.5MHz). Neither needs a clk_sys/PLL change.
#if (defined(SOUND_ULTRAGS) || defined(UG_BOARD_PICOMEM1)) && PICO_RP2040
    // PicoMEM (all modes): a clock drop would slow the PIO WAIT past the
    // Sprinter's ~105 ns IOCHRDY window for cycles arriving during SAVE.
    _Static_assert(PICO_FLASH_SPI_CLKDIV >= 4 && !(PICO_FLASH_SPI_CLKDIV & 1),
                   "ULTRAGS SAVE requires the supported Flash divider");
    _Static_assert(RP2_CLOCK_SPEED * 1000u / PICO_FLASH_SPI_CLKDIV <= 133000000u &&
                   RP2_CLOCK_SPEED * 1000u / 6u <= 133000000u,
                   "ULTRAGS SAVE Flash clock exceeds the supported limit");
#else
    // Preserve the existing save path in all other modes/MCUs.
    set_sys_clock_khz(240000, true);
#endif

    DBG_PUTCHAR('/');
    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(SETTINGS_SECTOR, FLASH_SECTOR_SIZE);    // last sector
    DBG_PUTCHAR('/');
    flash_range_program(SETTINGS_SECTOR, data, FLASH_PAGE_SIZE);
    restore_interrupts(ints);
#if !((defined(SOUND_ULTRAGS) || defined(UG_BOARD_PICOMEM1)) && PICO_RP2040)
    overclock_370mhz();
#endif
    DBG_PRINTF("settings saved");
}

void getDefaultSettings(Settings* settings)
{
    memcpy(settings, &defaultSettings, sizeof(Settings));
}
