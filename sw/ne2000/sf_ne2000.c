/* SPDX-License-Identifier: GPL-2.0-or-later
 * Byte-wide DP8390 datapath, with the RTL8019AS identification and register
 * views used by the Sprinter network kit. The caller owns the controller.
 */
#include "sf_ne2000.h"
#include <string.h>

enum {
    STOP = 1, START = 2, TXP = 4, RD_READ = 8, RD_WRITE = 16, RD_ABORT = 32,
    RD_MASK = 0x38,
    PRX = 1, PTX = 2, TXE = 8, OVW = 16, CNT = 32, RDC = 64, RST = 128
};

static void reset(sf_ne2000 *nic) {
    uint8_t mac[6];
    memcpy(mac, nic->prom_mac, sizeof(mac));
    uint32_t generation = nic->generation + 1;
    bool restore_mac = nic->mac_pending || memcmp(nic->station_mac, mac, 6);
    uint8_t latch = nic->reset_latch, duplex = nic->eeprom_duplex;
    /* A board reset resets the register file, not the physical packet RAM. */
    memset(nic, 0, offsetof(sf_ne2000, ram));
    memcpy(nic->prom_mac, mac, sizeof(mac));
    memcpy(nic->par, mac, sizeof(mac));
    nic->cr = STOP | RD_ABORT;
    nic->isr = RST;
    nic->dcr = 4;
    nic->config2 = 4;
    nic->config3 = 0x30 | duplex;
    nic->eeprom_duplex = duplex;
    memcpy(nic->station_mac, mac, 6);
    nic->mac_pending = restore_mac;
    nic->ee_data = 0xffff;
    nic->reset_latch = latch;
    nic->generation = generation;
}

void sf_nic_init(sf_ne2000 *nic, const uint8_t mac[6]) {
    memset(nic, 0, sizeof(*nic));
    memcpy(nic->station_mac, mac, 6);
    memcpy(nic->prom_mac, mac, 6);
    reset(nic);
}

void sf_nic_mac(sf_ne2000 *nic, const uint8_t mac[6]) {
    /* Called once at boot, before the host reads or programs the station identity. */
    memcpy(nic->par, mac, 6);
    memcpy(nic->station_mac, mac, 6);
    memcpy(nic->prom_mac, mac, 6);
}

static bool ram_address(uint16_t address) {
    return address >= SF_NIC_RAM_START && address < SF_NIC_RAM_END;
}

static bool ring_valid(const sf_ne2000 *nic) {
    return nic->pstart >= 0x40 && nic->pstop <= 0x60 && nic->pstart < nic->pstop &&
           nic->curr >= nic->pstart && nic->curr < nic->pstop &&
           nic->bnry >= nic->pstart && nic->bnry < nic->pstop;
}

static void advance_dma(sf_ne2000 *nic) {
    if (++nic->crda == (unsigned)nic->pstop * 256 && nic->pstop > nic->pstart)
        nic->crda = (unsigned)nic->pstart * 256;
    if (!--nic->rbcr) nic->isr |= RDC;
}

static uint8_t dma_read(sf_ne2000 *nic) {
    if (!nic->rbcr || (nic->cr & RD_MASK) != RD_READ) return 0xff;
    uint16_t address = nic->crda;
    uint8_t byte = 0xff;
    if (ram_address(address)) byte = nic->ram[address - SF_NIC_RAM_START];
    else if (address < 12) byte = nic->prom_mac[address / 2];
    else if (address < 32) byte = address >= 28 ? 0x57 : 0;
    advance_dma(nic);
    return byte;
}

static void dma_write(sf_ne2000 *nic, uint8_t value) {
    if (!nic->rbcr || (nic->cr & RD_MASK) != RD_WRITE) return;
    if (ram_address(nic->crda)) nic->ram[nic->crda - SF_NIC_RAM_START] = value;
    advance_dma(nic);
}

static uint16_t eeprom_word(const sf_ne2000 *nic, unsigned address) {
    if (address == 1) return (uint16_t)(0x30 | nic->eeprom_duplex) << 8;
    if (address >= 2 && address <= 4) {
        unsigned offset = (address - 2) * 2;
        return nic->prom_mac[offset] | (uint16_t)nic->prom_mac[offset + 1] << 8;
    }
    return address == 7 ? 0x5757 : 0;
}

static void eeprom_write(sf_ne2000 *nic, uint8_t value) {
    const uint8_t previous = nic->ee_pins;
    nic->ee_pins = value & 0xfe;
    if ((value & 0xc0) == 0x40) {
        nic->config2 = 4;
        nic->config3 = 0x30 | nic->eeprom_duplex;
        nic->ee_pins = 0;
        return;
    }
    if ((value & 0xc8) != 0x88 || !(previous & 8)) {
        nic->ee_bits = 0;
        nic->ee_shift = 0;
        nic->ee_data = 0xffff;
        return;
    }
    nic->ee_pins |= previous & 1;
    if ((previous & 4) || !(value & 4)) return;
    if (!nic->ee_bits && !(value & 2)) return;  /* Await start bit. */
    nic->ee_shift = nic->ee_shift << 1 | ((value >> 1) & 1);
    ++nic->ee_bits;
    if (nic->ee_bits == 9) {
        unsigned address = nic->ee_shift & 63;
        unsigned opcode = (nic->ee_shift >> 6) & 3;
        nic->ee_data = opcode == 2 ? eeprom_word(nic, address) : 0xffff;
        nic->ee_pins &= ~1u; /* Read dummy bit. */
        if (!opcode) nic->ee_write = (address & 0x30) == 0x30;
    } else if (nic->ee_bits > 9 && nic->ee_bits <= 25) {
        nic->ee_pins = (nic->ee_pins & ~1u) | (nic->ee_data >> 15);
        nic->ee_data <<= 1;
        if (nic->ee_bits == 25 && nic->ee_write && (nic->ee_shift >> 16 & 0xff) == 0x41)
            nic->eeprom_duplex = nic->ee_shift >> 8 & 0x40u;
    }
}

uint8_t sf_nic_read(sf_ne2000 *nic, uint8_t port) {
    if (!port) return nic->cr;
    if (port == 0x10) return dma_read(nic);
    if (port == 0x1f) {
        reset(nic);
        return nic->reset_latch;
    }
    if (port > 0x0f) return 0xff;
    switch (nic->cr >> 6) {
    case 0:
        switch (port) {
        case 1: return nic->clda;
        case 2: return nic->clda >> 8;
        case 3: return nic->bnry;
        case 4: return nic->tsr;
        case 5: return 0;
        case 6: return nic->fifo;
        case 7: return nic->isr;
        case 8: return nic->crda;
        case 9: return nic->crda >> 8;
        case 10: return 0x50;
        case 11: return 0x70;
        case 12: return nic->rsr;
        case 13: case 14: return 0;
        case 15: {
            uint8_t missed = nic->missed;
            nic->missed = 0;
            return missed;
        }
        }
        break;
    case 1:
        if (port < 7) return nic->par[port - 1];
        if (port == 7) return nic->curr;
        return nic->mar[port - 8];
    case 2:
        switch (port) {
        case 1: return nic->pstart;
        case 2: return nic->pstop;
        case 4: return nic->tpsr;
        case 12: return nic->rcr;
        case 13: return nic->tcr;
        case 14: return nic->dcr;
        case 15: return nic->imr;
        default: return 0;
        }
    case 3:
        switch (port) {
        case 1: return nic->ee_pins;
        case 5: return nic->config2;
        case 6: return nic->config3;
        default: return 0;
        }
    }
    return 0xff;
}

void sf_nic_write(sf_ne2000 *nic, uint8_t port, uint8_t value) {
    if (!port) {
        uint8_t old = nic->cr;
        nic->cr = (value & ~TXP) | (old & TXP);
        if (!(value & RD_MASK)) nic->cr |= RD_ABORT;
        if (value & STOP) {
            nic->isr |= RST;
            nic->tx_pending = false;
            nic->cr &= ~TXP;
        } else if (value & START) {
            nic->isr &= ~RST;
            if (!(value & 0xc0) && nic->par_dirty) {
                if (memcmp(nic->station_mac, nic->par, 6)) {
                    memcpy(nic->station_mac, nic->par, 6);
                    ++nic->generation;
                    nic->mac_pending = true;
                }
                nic->par_dirty = false;
            }
        }
        unsigned command = value & RD_MASK;
        if (command == RD_READ || command == RD_WRITE) {
            nic->crda = nic->rsar;
            if (!nic->rbcr && (value & START)) nic->isr |= RDC;
        }
        if ((value & TXP) && !(value & STOP) && !nic->tx_pending) {
            nic->cr |= TXP;
            nic->tsr = 0;
            nic->tx_pending = true;
        }
        return;
    }
    if (port == 0x10) { dma_write(nic, value); return; }
    if (port == 0x1f) { nic->reset_latch = value; reset(nic); return; }
    if (port > 0x0f) return;
    switch (nic->cr >> 6) {
    case 0:
        switch (port) {
        case 1: nic->pstart = value; break;
        case 2: nic->pstop = value; break;
        case 3: nic->bnry = value; break;
        case 4: nic->tpsr = value; break;
        case 5: nic->tbcr = (nic->tbcr & 0xff00) | value; break;
        case 6: nic->tbcr = (nic->tbcr & 0xff) | (uint16_t)value << 8; break;
        case 7: nic->isr &= ~(value & 0x7f); break;
        case 8: nic->rsar = (nic->rsar & 0xff00) | value; break;
        case 9: nic->rsar = (nic->rsar & 0xff) | (uint16_t)value << 8; break;
        case 10: nic->rbcr = (nic->rbcr & 0xff00) | value; break;
        case 11: nic->rbcr = (nic->rbcr & 0xff) | (uint16_t)value << 8; break;
        case 12: nic->rcr = value & 0x3f; break;
        case 13: nic->tcr = value & 0x1f; break;
        case 14: nic->dcr = value & 0x7f; break;
        case 15: nic->imr = value & 0x7f; break;
        }
        break;
    case 1:
        if (port < 7) {
            nic->par_dirty |= nic->par[port - 1] != value;
            nic->par[port - 1] = value;
        } else if (port == 7) nic->curr = value;
        else nic->mar[port - 8] = value;
        break;
    case 3:
        if (port == 1) eeprom_write(nic, value);
        else if ((nic->ee_pins & 0xc0) == 0xc0) {
            if (port == 5) nic->config2 = value;
            if (port == 6) nic->config3 = value;
        }
        break;
    }
}

static uint32_t crc_update(uint32_t crc, const uint8_t *data, size_t size) {
    static const uint32_t nibble[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    while (size--) {
        crc ^= *data++;
        crc = (crc >> 4) ^ nibble[crc & 15];
        crc = (crc >> 4) ^ nibble[crc & 15];
    }
    return crc;
}

uint32_t sf_nic_crc(const uint8_t *data, size_t size) {
    return ~crc_update(UINT32_MAX, data, size);
}

static bool accepts(const sf_ne2000 *nic, const uint8_t *dest) {
    static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};
    if (nic->rcr & 0x10) return true;
    if (!(dest[0] & 1)) return !memcmp(nic->par, dest, 6);
    if (!memcmp(broadcast, dest, 6)) return (nic->rcr & 4) != 0;
    if (!(nic->rcr & 8)) return false;
    uint32_t crc = ~sf_nic_crc(dest, 6);
    unsigned hash = 0;
    for (unsigned bit = 0; bit < 6; ++bit) hash = (hash << 1) | ((crc >> bit) & 1);
    return (nic->mar[hash >> 3] >> (hash & 7)) & 1;
}

static unsigned ring_put(sf_ne2000 *nic, unsigned address, const uint8_t *data, size_t size) {
    unsigned end = (unsigned)nic->pstop * 256;
    while (size) {
        size_t count = end - address;
        if (count > size) count = size;
        memcpy(nic->ram + (address - SF_NIC_RAM_START), data, count);
        data += count;
        size -= count;
        address += count;
        if (address == end) address = (unsigned)nic->pstart * 256;
    }
    return address;
}

bool sf_nic_receive(sf_ne2000 *nic, const uint8_t *frame, size_t size, uint32_t crc) {
    if ((nic->cr & (STOP | START)) != START || (nic->rcr & 0x20) ||
        (nic->isr & OVW) || !ring_valid(nic) || size < 14 || size > SF_NIC_FRAME ||
        !accepts(nic, frame)) return false;
    /* A raw Wi-Fi MSDU can omit Ethernet padding (e.g. a 42-byte ARP).
     * The emulated cable delivers at least 60 bytes before its FCS. */
    static const uint8_t zeros[60];
    size_t padding = size < sizeof(zeros) ? sizeof(zeros) - size : 0;
    unsigned pages = (size + padding + 8 + 255) / 256;
    unsigned available = (nic->bnry + nic->pstop - nic->pstart - nic->curr) %
                         (nic->pstop - nic->pstart);
    if (!available || pages >= available) {
        nic->isr |= OVW;
        nic->rsr = 0x10;
        if (++nic->missed == 0x80) nic->isr |= CNT;
        return false;
    }
    unsigned next = nic->curr + pages;
    if (next >= nic->pstop) next -= nic->pstop - nic->pstart;
    unsigned length = size + padding + 4;
    uint8_t status = 1 | ((frame[0] & 1) ? 0x20 : 0);
    uint8_t header[] = {status, next, length, length >> 8};

    unsigned address = ring_put(nic, (unsigned)nic->curr * 256, header, sizeof(header));
    address = ring_put(nic, address, frame, size);
    if (padding) {
        address = ring_put(nic, address, zeros, padding);
        crc = ~crc_update(~crc, zeros, padding);
    }
    uint8_t fcs[] = {crc, crc >> 8, crc >> 16, crc >> 24};
    nic->clda = ring_put(nic, address, fcs, sizeof(fcs));
    nic->curr = next;
    nic->rsr = status;
    nic->fifo = fcs[3];
    nic->isr |= PRX;
    return true;
}

const uint8_t *sf_nic_transmit(const sf_ne2000 *nic, size_t *size) {
    unsigned address = (unsigned)nic->tpsr * 256;
    *size = nic->tbcr;
    if (!nic->tx_pending || *size < 14 || *size > SF_NIC_FRAME ||
        !ram_address(address) || address + *size > SF_NIC_RAM_END) return NULL;
    return nic->ram + (address - SF_NIC_RAM_START);
}

void sf_nic_tx_complete(sf_ne2000 *nic, bool accepted) {
    size_t size;
    const uint8_t *frame = sf_nic_transmit(nic, &size);
    if (accepted && frame) {
        if (nic->tcr & 6) {
            memcpy(nic->loopback, frame, size);
            sf_nic_receive(nic, nic->loopback, size, sf_nic_crc(nic->loopback, size));
        }
        nic->clda = (unsigned)nic->tpsr * 256 + size;
        nic->tsr = 1;
        nic->isr |= PTX;
    } else {
        nic->tsr = 8;
        nic->isr |= TXE;
    }
    nic->cr &= ~TXP;
    nic->tx_pending = false;
}
