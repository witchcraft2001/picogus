/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "sf_ne2000.h"
#include <string.h>

enum { SF_NET_QUEUE = 4 };
typedef struct {
    uint16_t length;
    uint32_t generation, association;
    uint32_t fcs;
    uint8_t data[SF_NIC_FRAME];
} sf_frame;

typedef struct {
    uint32_t head, tail;
    sf_frame frames[SF_NET_QUEUE];
} sf_frame_queue;

typedef struct {
    char ssid[33], key[64];
} sf_wifi_credentials;

enum { SF_SCAN_LIMIT = 16, SF_SCAN_TIMEOUT = 0xfd, SF_SCAN_FAILED = 0xfe, SF_SCAN_BUSY = 0xff };
typedef struct {
    uint8_t signal_loss, protected_network, length, ssid[32];
} sf_scan_row;

typedef struct {
    uint8_t count, truncated;
    sf_scan_row rows[SF_SCAN_LIMIT];
} sf_scan_list;


typedef struct {
    sf_frame_queue rx, tx;
    uint32_t generation, association; /* zero while disconnected */
    uint32_t tx_drop_link_bus, tx_drop_queue, par_ready;
    uint8_t par[6];
    uint32_t scan_request, scan_done;
    uint8_t scan_result;
    sf_scan_list scan;
    uint32_t init_done;
    uint32_t factory_ready, join_ready, status_request, status_done;
    uint32_t tx_drop_link_radio, tx_drop_radio, rx_drop_queue;
    uint32_t radio_max_us;
    uint8_t factory_mac[6];
    sf_wifi_credentials credentials;
    char status[65];
} sf_net_exchange;

extern sf_net_exchange sf_net;

static inline uint32_t sf_load(const uint32_t *field) {
    return __atomic_load_n(field, __ATOMIC_ACQUIRE);
}
static inline void sf_store(uint32_t *field, uint32_t value) {
    __atomic_store_n(field, value, __ATOMIC_RELEASE);
}
static inline bool sf_frame_push(sf_frame_queue *q, const uint8_t *data,
                                 size_t length, uint32_t generation, uint32_t association, uint32_t fcs) {
    uint32_t head = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
    if (length > SF_NIC_FRAME || head - sf_load(&q->tail) >= SF_NET_QUEUE) return false;
    sf_frame *frame = &q->frames[head % SF_NET_QUEUE];
    memcpy(frame->data, data, length);
    frame->length = length;
    frame->generation = generation;
    frame->association = association;
    frame->fcs = fcs;
    sf_store(&q->head, head + 1);
    return true;
}
static inline sf_frame *sf_frame_peek(sf_frame_queue *q) {
    uint32_t tail = __atomic_load_n(&q->tail, __ATOMIC_RELAXED);
    return sf_load(&q->head) == tail ? NULL : &q->frames[tail % SF_NET_QUEUE];
}
static inline bool sf_frame_current(const sf_frame *frame, uint32_t generation, uint32_t association) {
    return association && frame->association == association && frame->generation == generation;
}
static inline void sf_frame_pop(sf_frame_queue *q) {
    sf_store(&q->tail, __atomic_load_n(&q->tail, __ATOMIC_RELAXED) + 1);
}
