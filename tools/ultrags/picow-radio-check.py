#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the production radio hooks with a simulated clock and RX queue."""
import argparse
from pathlib import Path
import shlex
import subprocess


ROOT = Path(__file__).resolve().parents[2]


def functions(path, *signatures):
    source = (ROOT / path).read_text()
    return "\n".join(source[start:source.index("\n}", start) + 2]
                     for start in map(source.index, signatures))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    source = args.out / "picow-radio-check.c"
    binary = args.out / "picow-radio-check"
    source.write_text(r'''
#include <assert.h>
#include <stdio.h>
#include "sf_net_shared.h"
sf_net_exchange sf_net;
enum { IDLE, EXEC, CANCEL, CYW43_ITF_STA };
enum { CYW43_LINK_BADAUTH = -3, CYW43_LINK_NONET, CYW43_LINK_FAIL };
static unsigned frame_state;
#define state frame_state
static bool gs_idle = true, ug_cfg, multicast_ok;
static uint32_t now, serviced_at, ug_service_max_us, calls, head_when_rendered;
static uint32_t wake_at = UINT32_MAX;
static struct { unsigned sem; } radio_context;
static sf_wifi_credentials credentials;
static const char *radio_failure;
static int link, cyw43_state;
typedef uint32_t absolute_time_t;
static absolute_time_t make_timeout_time_us(uint32_t us) { return now + us; }
static absolute_time_t absolute_time_min(uint32_t a, uint32_t b) { return a < b ? a : b; }
static bool time_reached(uint32_t end) { return now >= end; }
static void busy_wait_until(uint32_t end) { now = end; }
static bool sem_try_acquire(unsigned *sem) { (void)sem; return now >= wake_at; }
static uint32_t time_us_32(void) { return now; }
static bool ug_minimal_gs_idle(void) { return gs_idle; }
static bool ug_config_busy(const bool *busy) { return *busy; }
static void ug_minimal_dispatch(void) { assert(!ug_cfg); ++calls; }
static void ug_refill_audio(void) { head_when_rendered = sf_load(&sf_net.rx.head); }
uint32_t sf_nic_crc(const uint8_t *data, size_t length) { return data[0] + length; }
static int cyw43_wifi_get_rssi(int *self, int32_t *rssi) { (void)self; *rssi = -200; return 0; }
''' + functions("sw/ultrags/ug_minimal.c", "bool ug_minimal_work_pending(") + "\n" +
        functions("sw/ultrags/ug_play.cpp", "static void service_commands(", "void ug_picow_audio_poll(") + "\n" +
        functions("sw/ne2000/ug_picow_radio.c", "static void service_wait(", "void cyw43_cb_process_ethernet(",
                  "static char *append_drop_count(", "static void status_reply(") + r'''

int main(void) {
    service_wait(1000, true);
    assert(now == 1000 && calls == 0);
    frame_state = EXEC;
    wake_at = 1046;
    service_wait(1000, true);
    assert(now == 1064 && calls == 3);
    service_wait(100, false);
    assert(now == 1164 && calls == 6);
    frame_state = CANCEL;
    ug_cfg = true;
    service_wait(100, false);
    assert(now == 1264 && calls == 6);
    ug_cfg = false;
    ug_picow_audio_poll();
    frame_state = IDLE;
    gs_idle = false;
    service_wait(40, false);
    assert(calls == 8);

    uint8_t arp[42] = {0xff};
    sf_store(&sf_net.association, 1);
    for (unsigned i = 0; i <= SF_NET_QUEUE; ++i) {
        cyw43_cb_process_ethernet(NULL, CYW43_ITF_STA, sizeof(arp), arp);
        assert(head_when_rendered == (i < SF_NET_QUEUE ? i + 1 : SF_NET_QUEUE));
    }
    assert(sf_net.rx_drop_queue == 1);
    assert(sf_frame_peek(&sf_net.rx)->fcs == 0xff + sizeof(arp));
    sf_net.tx_drop_queue = 5;
    sf_net.tx_drop_radio = 2;
    sf_net.tx_drop_link_bus = UINT32_MAX;
    sf_net.tx_drop_link_radio = 1;
    memset(credentials.ssid, 'S', 32);
    status_reply(1);
    assert(sf_net.status_done == 1 && strlen(sf_net.status) == 64);
    assert(strstr(sf_net.status, " -200 dBm no mcast R01 Q05 T02 LFF"));
    sf_store(&sf_net.association, 0);
    status_reply(2);
    assert(!strcmp(sf_net.status, "Wi-Fi: joining R01 Q05 T02 LFF"));
    puts("Pico W radio: early wake, sound work and SAVE gates, RX before rendering, status bounds PASS");
}
''')
    subprocess.run([*shlex.split(args.cc), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "sw/ne2000"), str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary.resolve())], check=True)


if __name__ == "__main__":
    main()
