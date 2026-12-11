#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the assembled Pico W PIO decoder with its production C patch."""
import argparse
import importlib.util
from pathlib import Path
import shlex
import subprocess


ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("pio_model", Path(__file__).with_name("pio-isa-check.py"))
pio = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(pio)


def patched_programs(words, labels, configs, cc, out):
    source = (ROOT / "sw/ultrags/ug_handshake.c").read_text()
    start = source.index("static void patch_picow_ports(")
    patch = source[start:source.index("\n}", start) + 2]
    harness = out / "picow-classifier.c"
    executable = out / "picow-classifier"
    label_defines = "".join(f"#define ug_handshake_ior_offset_{key} {value}\n"
                            for key, value in labels.items())
    calls = "".join(f"emit({base}, {alias}, {net}, {int(gs)});\n"
                    for base, alias, net, gs in configs)
    harness.write_text("""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "common/picogus.h"
#include "sw/ne2000/ug_picow_net.h"
enum { pio_x = 1, pio_y = 2 };
static unsigned pio_encode_set(unsigned reg, unsigned value) { return 0xe000 | (reg << 5) | value; }
static unsigned pio_encode_jmp(unsigned pc) { return pc; }
static unsigned pio_encode_jmp_x_ne_y(unsigned pc) { return 0xa0 | pc; }
""" + label_defines + patch + "\nstatic const uint32_t original[] = {" +
        ",".join(map(str, words)) + """};
static void emit(uint16_t base, uint16_t alias, uint16_t net, bool gs) {
    volatile uint32_t words[32];
    for (unsigned i = 0; i < 32; i++) words[i] = original[i];
    patch_picow_ports(words, 0, base, alias, net, gs);
    for (unsigned i = 0; i < 32; i++) printf("%u ", (unsigned)words[i]);
    puts("");
}
int main(void) {
""" + calls + "return 0;\n}\n")
    subprocess.run([*shlex.split(cc), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT), "-I", str(ROOT / "sw"), str(harness),
                    "-o", str(executable)], check=True)
    return [list(map(int, line.split())) for line in
            subprocess.check_output([str(executable.resolve())], text=True).splitlines()]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    words, labels, wrap = pio.program(args.build / "ug_handshake_ior.pio.h", "ug_handshake_ior")
    assert len(words) == 32
    configs = [(0x2a0, 0xffff, 0x200, False), (0x2a0, 0x360, 0x320, True),
               (0x2e0, 0x200, 0xffff, False)]
    programs = patched_programs(words, labels, configs, args.cc, args.out)
    assert len(programs) == len(configs)
    count = 0
    for (base, alias, net, gs), patched in zip(configs, programs):
        owned_blocks = {base, alias if alias != 0xffff else 0x380, net, 0x1c0}
        if gs:
            owned_blocks.add(0xa0)
        for write in (False, True):
            for port in range(1024):
                sm = pio.native(words, labels, wrap, base, alias, gs=gs, write=write)
                sm.words[:] = patched
                sm.port, sm.data, sm.mux_delay = port, 0xcc, 16
                if write:
                    sm.dack = 0
                    sm.step()
                    sm.iow = 0
                else:
                    sm.ior = 0
                for _ in range(64):
                    sm.step()
                    if sm.pc == labels["parked"]:
                        break
                expected = port & ~31 in owned_blocks
                assert sm.pc == labels["parked"] and len(sm.rx) == 1 + write
                assert sm.held == expected and not sm.ads
                assert pio.address(sm, sm.rx[0]) == port and pio.tag(sm, sm.rx[0]) == expected
                if write and expected:
                    assert pio.data_byte(sm, sm.rx[1]) == 0xcc
                count += 1
        for port, value in ((0x1d0, 1), (0x1d1, 0), (0x1d2, 4)):
            sm = pio.native(words, labels, wrap, base, alias, gs=gs)
            sm.words[:] = patched
            assert pio.shared_read(sm, labels, port, value, delay=80, sample=32) == value
    old = pio.native(words, labels, wrap, 0x2a0, 0xffff)
    assert pio.shared_read(old, labels, 0x1d0, 1, delay=80, sample=32) == 0xff
    print(f"Pico W ISA: {count} captures, CONFIG replies with delayed ARM, late-WAIT control PASS")


if __name__ == "__main__":
    main()
