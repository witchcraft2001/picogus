/* SPDX-License-Identifier: GPL-2.0-or-later
 * Core 0 owns the ISA register file. The radio and audio run on core 1.
 */
#include "ug_picow_net.h"
#include "sf_net_shared.h"
#include "../../common/picogus.h"
#include "ultrags/ug_config.h"
#include "isa_io.pio.h"
#include "hardware/gpio.h"
#include "pico/unique_id.h"
#include <string.h>

sf_net_exchange sf_net;
static sf_ne2000 nic;
static sf_wifi_credentials candidate;
static unsigned string_size, status_index, incomplete_fields;
static bool string_complete, string_invalid;
static uint32_t status_request;
static unsigned scan_index;
static bool scan_missing;
static bool identity_fixed, startup_status;
static uint16_t mapped_base;

static void publish_irq(void) {
    gpio_put(IRQ_PIN, (nic.isr & nic.imr) != 0);
}

static void publish_credentials(const Settings *settings) {
    memcpy(sf_net.credentials.ssid, settings->WiFi.ssid, sizeof(sf_net.credentials.ssid));
    memcpy(sf_net.credentials.key, settings->WiFi.password, sizeof(sf_net.credentials.key));
    sf_store(&sf_net.join_ready, 1);
}

void sf_net_init(Settings *settings) {
    identity_fixed = startup_status = false;
    incomplete_fields = status_request = 0;
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    uint8_t mac[6];
    memcpy(mac, id.id + sizeof(id.id) - 6, sizeof(mac));
    mac[0] = (mac[0] & ~1u) | 2u;
    sf_nic_init(&nic, mac);
    if (!ug_picow_net_base_valid(settings->NE2K.basePort,
                                 settings->UltraGS.basePort, settings->UltraGS.bulkAlias))
        settings->NE2K.basePort = SF_NET_DISABLED;
    mapped_base = settings->NE2K.basePort;
    sf_store(&sf_net.generation, nic.generation);
    memcpy(candidate.ssid, settings->WiFi.ssid, sizeof(candidate.ssid));
    memcpy(candidate.key, settings->WiFi.password, sizeof(candidate.key));
    candidate.ssid[sizeof(candidate.ssid) - 1] = 0;
    candidate.key[sizeof(candidate.key) - 1] = 0;
    publish_credentials(settings);
}

bool sf_net_reset_profile(void) {
    if (sf_load(&sf_net.join_ready)) return false;
    nic.eeprom_duplex = 0;
    nic.config3 = 0x30;
    memset(&candidate, 0, sizeof(candidate));
    incomplete_fields = 0;
    memset(&sf_net.credentials, 0, sizeof(sf_net.credentials));
    sf_store(&sf_net.join_ready, 1);
    return true;
}

void sf_net_select(uint8_t selector) {
    if (selector == CMD_WIFISSID || selector == CMD_WIFIPASS) {
        incomplete_fields |= 1u << (selector - CMD_WIFISSID);
        string_size = 0;
        string_complete = false;
        string_invalid = false;
    }
}

void sf_net_discard_write(uint8_t selector) {
    if (selector == CMD_WIFISSID || selector == CMD_WIFIPASS) {
        incomplete_fields |= 1u << (selector - CMD_WIFISSID);
        string_invalid = true;
    }
}

void sf_net_cfg_write(Settings *settings, uint8_t selector, uint8_t value) {
    switch (selector) {
    case CMD_WIFISSID: case CMD_WIFIPASS: {
        /* Stage each complete string. APPLY is the only operation that
         * publishes a pair to the radio and commits it to Settings. */
        static char input[64];
        unsigned limit = selector == CMD_WIFISSID ? 32 : 63;
        if (string_complete || string_invalid) return;
        if (value) {
            if (string_size < limit) input[string_size++] = value;
            else { string_invalid = true; ug_cfg.result = 2; }
        } else {
            char *destination = selector == CMD_WIFISSID ? candidate.ssid : candidate.key;
            memset(destination, 0, limit + 1);
            memcpy(destination, input, string_size);
            memset(input, 0, sizeof(input));
            incomplete_fields &= ~(1u << (selector - CMD_WIFISSID));
            string_complete = true;
        }
        break;
    }
    case CMD_WIFIAPPLY:
        if (incomplete_fields) { ug_cfg.result = 2; break; }
        if (sf_load(&sf_net.join_ready)) { ug_cfg.result = 5; break; }
        memcpy(settings->WiFi.ssid, candidate.ssid, sizeof(candidate.ssid));
        memcpy(settings->WiFi.password, candidate.key, sizeof(candidate.key));
        publish_credentials(settings);
        ug_cfg.result = 0;
        break;
    case CMD_WIFISCAN: {
        uint32_t request = sf_load(&sf_net.scan_request);
        scan_index = 0;
        scan_missing = false;
        if (value == 1) { /* replay the last list without changing its order */
            scan_missing = !request || sf_load(&sf_net.scan_done) != request;
            break;
        }
        if (sf_load(&sf_net.scan_done) == request) {
            ++request;
            sf_store(&sf_net.scan_request, request ? request : 1);
        }
        break;
    }
    case CMD_WIFISTAT:
        status_index = 0;
        startup_status = !sf_load(&sf_net.init_done);
        if (startup_status) break;
        if (sf_load(&sf_net.status_done) == status_request) {
            ++status_request;
            if (!status_request) ++status_request;
        }
        sf_store(&sf_net.status_request, status_request);
        break;
    }
}

/* Byte zero is the count (bit 6 means more were seen) or an error.
 * It advances only when ready. Then come count fixed 35-byte rows. */
uint8_t sf_net_scan_read(void) {
    uint32_t request = sf_load(&sf_net.scan_request);
    if (scan_missing) return 0xfc;
    if (!request || sf_load(&sf_net.scan_done) != request) return SF_SCAN_BUSY;
    if (!scan_index) {
        if (sf_net.scan_result) return sf_net.scan_result;
        scan_index++;
        return sf_net.scan.count | (sf_net.scan.truncated ? 0x40 : 0);
    }
    _Static_assert(sizeof(sf_scan_row) == 35, "FNETCFG scan record ABI");
    if (scan_index - 1 >= sf_net.scan.count * sizeof(sf_scan_row)) return 0;
    return ((const uint8_t *)sf_net.scan.rows)[scan_index++ - 1];
}

uint8_t sf_net_status_read(void) {
    const char *snapshot = "Wi-Fi: initializing Pico W";
    if (!startup_status) {
        if (!status_request || sf_load(&sf_net.status_done) != status_request) return 0xff;
        snapshot = sf_net.status;
    }
    uint8_t value = snapshot[status_index];
    if (value && status_index + 1 < sizeof(sf_net.status)) ++status_index;
    return value;
}

/* Keep BASE discoverable from the first ISA cycle. If the host uses the
 * controller before the radio probe finishes, keep the board's unicast MAC
 * for this boot and program the same address into the station. Otherwise
 * publish the factory MAC. A PROM read can never straddle two identities. */
static void choose_identity(void) {
    if (sf_load(&sf_net.factory_ready)) sf_nic_mac(&nic, sf_net.factory_mac);
    else nic.mac_pending = true;
    identity_fixed = true;
}

uint8_t sf_net_read(uint8_t port) {
    /* ID registers and RAM diagnostics may run before the radio is ready.
     * Freeze the identity before reading PROM, PAR, or the serial EEPROM. */
    if (!identity_fixed && ((port == 0x10 && nic.crda < 32) ||
        ((nic.cr >> 6) == 1 && port >= 1 && port <= 6) ||
        ((nic.cr >> 6) == 3 && port == 1))) choose_identity();
    uint8_t old_isr = nic.isr;
    uint8_t result = sf_nic_read(&nic, port);
    if (port == 0x1f) sf_store(&sf_net.generation, nic.generation);
    if (old_isr != nic.isr) publish_irq();
    return result;
}

void sf_net_write(uint8_t port, uint8_t value) {
    if (!identity_fixed && (((nic.cr >> 6) == 1 && port >= 1 && port <= 6) ||
        ((nic.cr >> 6) == 3 && port == 1))) choose_identity();
    uint32_t generation = nic.generation;
    uint8_t old_irq = nic.isr & nic.imr;
    sf_nic_write(&nic, port, value);
    if (generation != nic.generation) sf_store(&sf_net.generation, nic.generation);
    if (old_irq != (nic.isr & nic.imr)) publish_irq();
}

uint16_t ug_picow_net_base(void) { return mapped_base; }

void sf_net_set_base(uint16_t base) {
    if (mapped_base == base) return;
    mapped_base = base;
    (void)sf_nic_read(&nic, 0x1f);
    sf_store(&sf_net.generation, nic.generation);
    publish_irq();
}

void sf_net_bus_poll(void) {
    if (!identity_fixed && sf_load(&sf_net.init_done)) choose_identity();
    if (nic.mac_pending && !sf_load(&sf_net.par_ready)) {
        memcpy(sf_net.par, nic.station_mac, 6);
        sf_store(&sf_net.par_ready, 1);
        nic.mac_pending = false;
    }
    sf_frame *incoming = sf_frame_peek(&sf_net.rx);
    if (!nic.tx_pending && !incoming) return;
    uint8_t old_irq = nic.isr & nic.imr;
    uint32_t association = sf_load(&sf_net.association);
    if (nic.mac_pending || sf_load(&sf_net.par_ready) || sf_load(&sf_net.join_ready))
        association = 0;
    bool enabled = mapped_base != SF_NET_DISABLED;
    if (nic.tx_pending) {
        size_t length;
        const uint8_t *frame = sf_nic_transmit(&nic, &length);
        bool accepted = frame && enabled;
        if (accepted && !(nic.tcr & 6)) {
            if (!association) {
                __atomic_fetch_add(&sf_net.tx_drop_link_bus, 1, __ATOMIC_RELAXED);
            } else {
                accepted = sf_frame_push(&sf_net.tx, frame, length, nic.generation, association, 0);
                if (!accepted) __atomic_fetch_add(&sf_net.tx_drop_queue, 1, __ATOMIC_RELAXED);
            }
        }
        sf_nic_tx_complete(&nic, accepted);
    }
    if (incoming) {
        if (enabled && sf_frame_current(incoming, nic.generation, association))
            sf_nic_receive(&nic, incoming->data, incoming->length, incoming->fcs);
        sf_frame_pop(&sf_net.rx);
    }
    if (old_irq != (nic.isr & nic.imr)) publish_irq();
}
