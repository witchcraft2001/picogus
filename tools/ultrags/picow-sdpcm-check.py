#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the build's actual SDPCM send functions against simulated SPI."""
import argparse
from pathlib import Path
import shlex
import subprocess


def definition(source, signature):
    start = source.index(signature)
    end = source.index("\n}", start) + 2
    if source[end] == ";":
        end += 1
    return source[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    driver = args.driver.read_text()
    test = args.out / "sdpcm-check.c"
    binary = args.out / "sdpcm-check"
    test.write_text(r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CYW43_VDEBUG(...) ((void)0)
#define CYW43_FAIL_FAST_CHECK(result) (result)
#define CYW43_WRITE_BYTES_PAD(size) (((size) + 3u) & ~3u)
enum {
    SDPCM_HEADER_LEN = 12, CONTROL_HEADER = 0, DATA_HEADER = 2,
    WLAN_FUNCTION = 2, WLC_SET_VAR = 263, WLC_GET_VAR = 262,
    CDCF_IOC_ID_SHIFT = 16, CDCF_IOC_IF_SHIFT = 12, CYW43_EINVAL = 22
};
#define CDCF_IOC_ID_MASK 0xffff0000u
typedef struct {
    uint8_t wwd_sdpcm_packet_transmit_sequence_number;
    uint16_t wwd_sdpcm_requested_ioctl_id;
    uint8_t spid_buf[2048];
} cyw43_int_t;

static int credit_error, write_error;
static size_t sent_size;
static uint8_t sent[2048];
static int cyw43_sdpcm_wait_for_credit(cyw43_int_t *self) {
    /* Receiving an Ethernet frame can overwrite the entire RX buffer. */
    memset(self->spid_buf, 0xa5, sizeof(self->spid_buf));
    return credit_error;
}
static int cyw43_write_bytes(cyw43_int_t *self, uint32_t function, uint32_t addr,
                            size_t size, const uint8_t *buf) {
    (void)self;
    assert(function == WLAN_FUNCTION && addr == 0 && size <= sizeof(sent));
    sent_size = size;
    memcpy(sent, buf, size);
    return write_error;
}
""" + "\n".join(definition(driver, symbol) for symbol in (
        "struct sdpcm_header_t {",
        "static int cyw43_sdpcm_send_common(",
        "struct ioctl_header_t {",
        "static int cyw43_send_ioctl(",
    )) + r"""

int main(void) {
    cyw43_int_t chip = {0};
    unsigned char payload[] = "clmload";
    unsigned char *shared = chip.spid_buf + SDPCM_HEADER_LEN + 16;
    memcpy(shared, payload, sizeof(payload));
    assert(cyw43_send_ioctl(&chip, 2, WLC_SET_VAR, sizeof(payload), shared, 1) == 0);
    assert(chip.wwd_sdpcm_packet_transmit_sequence_number == 1);
    assert(sent_size == 36);
    struct sdpcm_header_t sdpcm;
    memcpy(&sdpcm, sent, sizeof(sdpcm));
    assert(sdpcm.size == 36 && sdpcm.sequence == 0 && sdpcm.channel_and_flags == CONTROL_HEADER);
    struct ioctl_header_t header;
    memcpy(&header, sent + SDPCM_HEADER_LEN, sizeof(header));
    assert(header.cmd == WLC_SET_VAR && header.len == sizeof(payload));
    assert(header.flags == ((1u << 16) | (1u << 12) | 2u));
    assert(!memcmp(sent + SDPCM_HEADER_LEN + sizeof(header), payload, sizeof(payload)));

    sent_size = 0;
    credit_error = -110;
    assert(cyw43_send_ioctl(&chip, 2, WLC_SET_VAR, sizeof(payload), payload, 0) == -110);
    assert(sent_size == 0 && chip.wwd_sdpcm_requested_ioctl_id == 1);
    assert(chip.wwd_sdpcm_packet_transmit_sequence_number == 1);

    credit_error = 0;
    write_error = -5;
    assert(cyw43_send_ioctl(&chip, 2, WLC_SET_VAR, 1, payload, 0) == -5);
    assert(chip.wwd_sdpcm_packet_transmit_sequence_number == 1);
    write_error = 0;
    assert(cyw43_send_ioctl(&chip, 2, WLC_SET_VAR, 1, payload, 0) == 0);
    assert(chip.wwd_sdpcm_packet_transmit_sequence_number == 2);
    assert(sent_size == 32 && sent[28] == payload[0]);
    assert(sent[29] == 0 && sent[30] == 0 && sent[31] == 0);
    puts("CYW43 SDPCM: RX during IOCTL, timeout, failed TX and padding PASS");
}
""")
    subprocess.run([*shlex.split(args.cc), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    str(test), "-o", str(binary)], check=True)
    subprocess.run([str(binary.resolve())], check=True)


if __name__ == "__main__":
    main()
