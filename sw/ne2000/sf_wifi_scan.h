/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "sf_net_shared.h"

/* The SDK reports BSSIDs. Show each network/security pair once, with the
 * strongest signal first. A zero-length SSID is a hidden network. */
static inline void sf_scan_add(sf_scan_list *list, const uint8_t *ssid, size_t length,
                               int rssi, bool protected_network) {
    if (length > sizeof(list->rows[0].ssid)) return;
    static const uint8_t zeros[32];
    if (!memcmp(ssid, zeros, length)) length = 0; /* Some APs pad a hidden name. */
    int loss = rssi < 0 ? -rssi : 0; /* RSSI is int16_t in the SDK. */
    if (loss > 127) loss = 127;
    unsigned pos = 0;
    while (pos < list->count) {
        const sf_scan_row *row = &list->rows[pos];
        if (row->length == length && row->protected_network == protected_network &&
            !memcmp(row->ssid, ssid, length)) {
            if (row->signal_loss <= loss) return;
            break;
        }
        ++pos;
    }
    if (pos == list->count) {
        if (pos == SF_SCAN_LIMIT) {
            list->truncated = 1;
            --pos;
            if (loss >= list->rows[pos].signal_loss) return;
        } else {
            ++list->count;
        }
    }
    while (pos && list->rows[pos - 1].signal_loss > loss) {
        list->rows[pos] = list->rows[pos - 1];
        --pos;
    }
    list->rows[pos] = (sf_scan_row){ .signal_loss = loss, .protected_network = protected_network,
                                     .length = length };
    memcpy(list->rows[pos].ssid, ssid, length);
}
