/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "ug_picow_net.h"
#include "sf_wifi_scan.h"
#include "cyw43.h"
#include "cyw43_country.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "ultrags/ug_hwmap.h"
#include "pico/async_context_poll.h"
#include "pico/cyw43_driver.h"
#include "pico/time.h"
#include <string.h>

#ifndef UG_PICOW_COUNTRY
#define UG_PICOW_COUNTRY CYW43_COUNTRY_WORLDWIDE
#endif

static async_context_poll_t radio_context;
static sf_wifi_credentials credentials;
static uint8_t current_mac[6], desired_mac[6];
static bool ready, mac_override, multicast_ok, associated;
static uint32_t next_association;
static int link;
static uint32_t retry_at, sample_at;
static const char *radio_failure;
static unsigned radio_pio_offset, radio_pio_length;

/* The SDK raw-frame path always passes false for is_pbuf. */
struct pbuf;
uint16_t pbuf_copy_partial(const struct pbuf *p, void *dest, uint16_t length, uint16_t offset) {
    (void)p; (void)dest; (void)length; (void)offset;
    return 0;
}

bool __wrap_pio_claim_free_sm_and_add_program_for_gpio_range(const pio_program_t *program,
        PIO *pio, uint *sm, uint *offset, uint gpio_base, uint gpio_count, bool set_base) {
    (void)set_base;
    /* The radio is the sole client of this allocator in the UltraGS image. */
    if (gpio_base != CYW43_PIN_WL_DATA_IN ||
        gpio_count != CYW43_PIN_WL_CLOCK - CYW43_PIN_WL_DATA_IN + 1 ||
        pio_sm_is_claimed(pio1, 0) ||
        !pio_can_add_program(pio1, program)) return false;
    pio_sm_claim(pio1, 0);
    int placement = pio_add_program(pio1, program);
    if (placement < 0) {
        pio_sm_unclaim(pio1, 0);
        return false;
    }
    *pio = pio1;
    *sm = 0;
    *offset = radio_pio_offset = (unsigned)placement;
    radio_pio_length = program->length;
    return true;
}

static bool due(uint32_t now, uint32_t deadline) {
    return (int32_t)(now - deadline) >= 0;
}

/* Linker wrappers for the SDK's synchronous waits. Core 1 is the only
 * caller of the SDK. Never re-enter the radio or flash maintenance here. */
static void service_wait(uint32_t duration, bool wake_on_work) {
    absolute_time_t end = make_timeout_time_us(duration);
    if (!wake_on_work && duration < 30) { busy_wait_until(end); return; }
    do {
        /* Preserve the SDK's early wake on a driver IRQ. Delay wrappers
         * still wait for their full interval, even with pending work. */
        ug_picow_audio_poll();
        if (wake_on_work && sem_try_acquire(&radio_context.sem)) return;
        busy_wait_until(absolute_time_min(end, make_timeout_time_us(32)));
    } while (!time_reached(end));
}

void __wrap_cyw43_delay_ms(uint32_t ms) { service_wait(ms * 1000u, false); }
void __wrap_cyw43_delay_us(uint32_t us) { service_wait(us, false); }
void __wrap_cyw43_await_background_or_timeout_us(uint32_t us) { service_wait(us, true); }

/* Link events run on the polling core, also from inside blocking ioctls.
 * Never enter the driver recursively here. */
void cyw43_cb_tcpip_set_link_up(cyw43_t *self, int itf) {
    (void)self;
    if (itf == CYW43_ITF_STA) {
        associated = true;
        sample_at = time_us_32();
    }
}

void cyw43_cb_tcpip_set_link_down(cyw43_t *self, int itf) {
    (void)self;
    if (itf == CYW43_ITF_STA) {
        associated = false;
        sf_store(&sf_net.association, 0);
        sample_at = time_us_32();
    }
}

void cyw43_cb_process_ethernet(void *self, int itf, size_t length, const uint8_t *data) {
    (void)self;
    uint32_t association = sf_load(&sf_net.association);
    if (itf == CYW43_ITF_STA && association && length >= 14 && length <= SF_NIC_FRAME) {
        uint32_t generation = sf_load(&sf_net.generation);
        if (!sf_frame_push(&sf_net.rx, data, length, generation, association, sf_nic_crc(data, length)))
            ++sf_net.rx_drop_queue;
    }
    /* The peer can consume the frame while we service the audio side. */
    ug_picow_audio_poll();
}

static int set_var(const char *name, const void *value, size_t size) {
    uint8_t buffer[24];
    size_t prefix = strlen(name) + 1;
    memcpy(buffer, name, prefix);
    memcpy(buffer + prefix, value, size);
    return cyw43_ioctl(&cyw43_state, CYW43_IOCTL_SET_VAR, prefix + size,
                       buffer, CYW43_ITF_STA);
}

static int get_station_mac(uint8_t mac[6]) {
    uint8_t buffer[sizeof("cur_etheraddr") + 6] = "cur_etheraddr";
    int result = cyw43_ioctl(&cyw43_state, CYW43_IOCTL_GET_VAR, sizeof(buffer), buffer, CYW43_ITF_STA);
    if (!result) memcpy(mac, buffer, 6);
    return result;
}

static bool valid_mac(const uint8_t mac[6]) {
    static const uint8_t zero[6];
    return !(mac[0] & 1) && memcmp(mac, zero, sizeof(zero));
}

static bool enable_multicast(void) {
    uint32_t enabled = 1;
    if (set_var("allmulti", &enabled, sizeof(enabled))) return false;
    uint8_t reply[sizeof("allmulti") + sizeof(enabled)] = "allmulti";
    if (cyw43_ioctl(&cyw43_state, CYW43_IOCTL_GET_VAR, sizeof(reply), reply, CYW43_ITF_STA))
        return false;
    memcpy(&enabled, reply, sizeof(enabled));
    return enabled == 1;
}

static void init_radio(void) {
    async_context_t *context = &radio_context.core;
    if (!async_context_poll_init_with_defaults(&radio_context)) {
        radio_failure = "Err: Pico W context";
        return;
    }
    if (!cyw43_driver_init(context)) {
        async_context_deinit(context);
        radio_failure = "Err: Pico W driver";
        return;
    }
    /* The SDK claims the first free DMA channels. Park idle PSRAM channels
     * during radio setup so a failed memory probe cannot give them to Wi-Fi.
     * Release only our temporary claims, including on setup failure. */
    uint32_t parked_dma = 0;
    for (unsigned ch = UG_DMA_PSRAM_TX; ch <= UG_DMA_CRC; ++ch) {
        if (!dma_channel_is_claimed(ch)) {
            dma_channel_claim(ch);
            parked_dma |= 1u << ch;
        }
    }
    cyw43_wifi_set_up(&cyw43_state, CYW43_ITF_STA, true, UG_PICOW_COUNTRY);
    for (unsigned ch = UG_DMA_PSRAM_TX; ch <= UG_DMA_CRC; ++ch)
        if (parked_dma & (1u << ch)) dma_channel_unclaim(ch);
    if (!(cyw43_state.itf_state & (1u << CYW43_ITF_STA)) ||
        get_station_mac(current_mac) || !valid_mac(current_mac) || !radio_pio_length ||
        !ug_hw_picow_resources_ok(true)) {
        /* SDK 2.1.1 skips its low-level deinit if bus_init failed before
         * installing cyw43_poll. spi_init may already own an SM and DMA. */
        if (!cyw43_poll) cyw43_ll_deinit(&cyw43_state.cyw43_ll);
        cyw43_driver_deinit(context);
        async_context_deinit(context);
        radio_pio_length = 0;
        gpio_put(CYW43_PIN_WL_REG_ON, 0);
        radio_failure = ug_hw_picow_resources_ok(false) ?
                        "Err: Pico W unavailable" : "Err: Pico W PIO/DMA";
        return;
    }
    ug_hw_note_program(pio1, radio_pio_offset, radio_pio_length, "picow-gspi");
    memcpy(sf_net.factory_mac, current_mac, 6);
    sf_store(&sf_net.factory_ready, 1);
    cyw43_wifi_pm(&cyw43_state, cyw43_pm_value(CYW43_NO_POWERSAVE_MODE, 20, 1, 1, 1));
    ready = true;
    radio_failure = NULL;
}

static void start_join(void) {
    sf_store(&sf_net.association, 0);
    associated = false;
    link = CYW43_LINK_DOWN;
    sample_at = time_us_32();
    multicast_ok = false;
    cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    const uint8_t *mac = mac_override ? desired_mac : sf_net.factory_mac;
    if (!valid_mac(mac)) {
        radio_failure = "Err: invalid station MAC";
        return;
    }
    if (memcmp(mac, current_mac, 6)) {
        /* cyw43_wifi_leave only disassociates. Firmware accepts an address
         * change while down. Encodings are (WLC command << 1) | SET. */
        enum { IOCTL_DOWN = (3 << 1) | 1, IOCTL_UP = (2 << 1) | 1 };
        int result = cyw43_ioctl(&cyw43_state, IOCTL_DOWN, 0, NULL, CYW43_ITF_STA);
        if (!result) result = set_var("cur_etheraddr", mac, 6);
        int up = cyw43_ioctl(&cyw43_state, IOCTL_UP, 0, NULL, CYW43_ITF_STA);
        if (result || up || get_station_mac(current_mac) || memcmp(mac, current_mac, 6)) {
            memset(current_mac, 0, sizeof(current_mac)); /* force readback on retry */
            radio_failure = "Err: Pico W MAC rejected";
            return;
        }
    }
    radio_failure = NULL;
    if (!credentials.ssid[0]) return;
    size_t key_len = strlen(credentials.key);
    int result = cyw43_wifi_join(&cyw43_state, strlen(credentials.ssid),
                                (const uint8_t *)credentials.ssid, key_len,
                                (const uint8_t *)credentials.key,
                                key_len ? CYW43_AUTH_WPA2_MIXED_PSK : CYW43_AUTH_OPEN,
                                NULL, CYW43_CHANNEL_NONE);
    if (result) link = CYW43_LINK_FAIL;
}

static char *append_drop_count(char *out, char label, uint32_t first, uint32_t second) {
    static const char hex[] = "0123456789ABCDEF";
    unsigned count = first >= 255 || second >= 255 - first ? 255 : first + second;
    *out++ = ' ';
    *out++ = label;
    *out++ = hex[count >> 4];
    *out++ = hex[count & 15];
    return out;
}

static void status_reply(uint32_t request) {
    bool connected = !radio_failure && sf_load(&sf_net.association) != 0;
    const char *message = radio_failure;
    if (!message) {
        if (connected) message = "Connected to ";
        else if (!credentials.ssid[0]) message = "Wi-Fi: no SSID";
        else if (link == CYW43_LINK_BADAUTH) message = "Err: Authentication failure";
        else if (link == CYW43_LINK_NONET) message = "Err: SSID not found";
        else if (link == CYW43_LINK_FAIL) message = "Err: Connection failed";
        else message = "Wi-Fi: joining";
    }
    char *end = sf_net.status + strlen(message);
    memcpy(sf_net.status, message, end - sf_net.status);
    if (connected) {
        /* Reserve four counters, RSSI and the terminator in the 64-byte
         * FNETCFG ABI. Truncate only the displayed SSID if necessary. */
        const char *limit = sf_net.status + sizeof(sf_net.status) - 1 - 16 - 9;
        if (!multicast_ok) limit -= 9;
        for (const unsigned char *c = (const unsigned char *)credentials.ssid; *c && end < limit; ++c)
            *end++ = *c >= 32 && *c < 127 ? *c : '?';
        int32_t rssi;
        if (!cyw43_wifi_get_rssi(&cyw43_state, &rssi) && rssi <= 0 && rssi >= -200) {
            *end++ = ' '; *end++ = '-';
            unsigned db = (unsigned)-rssi;
            if (db >= 100) *end++ = '0' + db / 100;
            if (db >= 10) *end++ = '0' + db / 10 % 10;
            *end++ = '0' + db % 10;
            memcpy(end, " dBm", 4);
            end += 4;
        }
        if (!multicast_ok) {
            memcpy(end, " no mcast", 9);
            end += 9;
        }
    }
    end = append_drop_count(end, 'R', sf_net.rx_drop_queue, 0);
    end = append_drop_count(end, 'Q', sf_load(&sf_net.tx_drop_queue), 0);
    end = append_drop_count(end, 'T', sf_net.tx_drop_radio, 0);
    end = append_drop_count(end, 'L', sf_load(&sf_net.tx_drop_link_bus), sf_net.tx_drop_link_radio);
    *end = 0;
    sf_store(&sf_net.status_done, request);
}

/* All callbacks run on the polling core. After publishing scan_done the
 * list is immutable until core 0 requests another scan. */
static uint32_t active_scan, scan_deadline;

static int scan_result(void *env, const cyw43_ev_scan_result_t *ap) {
    (void)env;
    if (active_scan && ap)
        sf_scan_add(&sf_net.scan, ap->ssid, ap->ssid_len, ap->rssi, ap->auth_mode != 0);
    return 0;
}

static void service_scan(void) {
    uint32_t request = sf_load(&sf_net.scan_request);
    if (request == sf_load(&sf_net.scan_done)) return;
    uint8_t error = 0;
    if (!ready) {
        error = SF_SCAN_FAILED;
    } else if (!active_scan) {
        sf_net.scan.count = sf_net.scan.truncated = 0;
        cyw43_wifi_scan_options_t options = {0};
        active_scan = request;
        scan_deadline = time_us_32() + 12000000u;
        if (!cyw43_wifi_scan(&cyw43_state, &options, NULL, scan_result)) return;
        /* SDK 2.1.1 sets the pending state before issuing the scan IOCTL. */
        cyw43_state.wifi_scan_state = 0;
        error = SF_SCAN_FAILED;
    } else if (cyw43_wifi_scan_active(&cyw43_state)) {
        if (!due(time_us_32(), scan_deadline)) return;
        error = SF_SCAN_TIMEOUT;
    }
    active_scan = 0;
    sf_net.scan_result = error;
    sf_store(&sf_net.scan_done, request);
}

void ug_picow_radio_poll(void) {
    uint32_t start = time_us_32();
    bool reconfigure = sf_load(&sf_net.join_ready);
    if (reconfigure) {
        sf_store(&sf_net.association, 0);
        credentials = sf_net.credentials;
        credentials.ssid[32] = 0;
        credentials.key[63] = 0;
        sf_store(&sf_net.join_ready, 0);
    }
    if (!ready && (!radio_failure || reconfigure)) {
        init_radio();
        sf_store(&sf_net.init_done, 1);
    }
    if (sf_load(&sf_net.par_ready)) {
        uint8_t mac[6];
        memcpy(mac, sf_net.par, sizeof(mac));
        if (!mac_override || memcmp(mac, desired_mac, 6)) {
            mac_override = true;
            memcpy(desired_mac, mac, 6);
            if (ready && (radio_failure || memcmp(mac, current_mac, 6))) {
                sf_store(&sf_net.association, 0);
                reconfigure = true;
            }
        }
        sf_store(&sf_net.par_ready, 0);
    }
    if (ready) {
        if (reconfigure || (!active_scan && credentials.ssid[0] && link <= 0 && due(start, retry_at))) {
            start_join();
            retry_at = time_us_32() + 10000000u;
        }
        async_context_poll(&radio_context.core);
        uint32_t now = time_us_32();
        if (due(now, sample_at)) {
            link = cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA);
            if (link > 0 && (!associated || !credentials.ssid[0] || radio_failure))
                link = CYW43_LINK_DOWN;
            if (link > 0 && !sf_load(&sf_net.association)) {
                multicast_ok = enable_multicast();
                if (associated) {
                    if (++next_association == 0) ++next_association;
                    sf_store(&sf_net.association, next_association);
                }
            } else if (link <= 0) {
                sf_store(&sf_net.association, 0);
            }
            sample_at = now + 100000u;
            if (link > 0) retry_at = now + 3000000u;
        }
    }
    service_scan();
    uint32_t request = sf_load(&sf_net.status_request);
    if (request != sf_load(&sf_net.status_done)) status_reply(request);
    sf_frame *frame = sf_frame_peek(&sf_net.tx);
    if (frame) {
        if (!sf_frame_current(frame, sf_load(&sf_net.generation), sf_load(&sf_net.association)))
            ++sf_net.tx_drop_link_radio;
        else {
            int result = cyw43_send_ethernet(&cyw43_state, CYW43_ITF_STA,
                                             frame->length, frame->data, false);
            if (result) ++sf_net.tx_drop_radio;
        }
        sf_frame_pop(&sf_net.tx);
    }
    uint32_t elapsed = time_us_32() - start;
    if (elapsed > sf_net.radio_max_us) sf_net.radio_max_us = elapsed;
}
