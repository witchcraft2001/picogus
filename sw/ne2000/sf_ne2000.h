/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { SF_NIC_FRAME = 1518, SF_NIC_RAM_START = 0x4000, SF_NIC_RAM_END = 0x6000 };

typedef struct {
    uint8_t prom_mac[6], par[6], station_mac[6], mar[8];
    uint8_t cr, isr, imr, tsr, rsr, rcr, tcr, dcr;
    uint8_t pstart, pstop, bnry, curr, tpsr, missed, fifo, reset_latch;
    uint16_t rsar, crda, rbcr, tbcr, clda;
    uint8_t config2, config3, eeprom_duplex, ee_pins, ee_bits;
    uint32_t ee_shift;
    uint16_t ee_data;
    bool ee_write, par_dirty, mac_pending, tx_pending;
    uint32_t generation;
    uint8_t ram[SF_NIC_RAM_END - SF_NIC_RAM_START];
    uint8_t loopback[SF_NIC_FRAME];
} sf_ne2000;

void sf_nic_init(sf_ne2000 *nic, const uint8_t mac[6]);
void sf_nic_mac(sf_ne2000 *nic, const uint8_t mac[6]);
uint8_t sf_nic_read(sf_ne2000 *nic, uint8_t port);
void sf_nic_write(sf_ne2000 *nic, uint8_t port, uint8_t value);
uint32_t sf_nic_crc(const uint8_t *frame, size_t size);
bool sf_nic_receive(sf_ne2000 *nic, const uint8_t *frame, size_t size, uint32_t crc);
const uint8_t *sf_nic_transmit(const sf_ne2000 *nic, size_t *size);
void sf_nic_tx_complete(sf_ne2000 *nic, bool accepted);

#ifdef __cplusplus
}
#endif
