#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Decode actual pioasm opcodes with a PCM510x FMT=1 receiver model.

Checks bit alignment, channel polarity, signed samples, consecutive frames,
and the real UltraGS packing helper. This is not an electrical/hardware test.
"""
import argparse
import hashlib
import json
import random
import re
import struct
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def instructions(header, name):
    text = header.read_text()
    body = re.search(rf'{name}_program_instructions\[\] = \{{(.*?)\}};', text, re.S)[1]
    words = [int(x, 16) for x in re.findall(r'^\s*(0x[0-9a-f]+),', body, re.M)]
    entry = int(re.search(rf'{name}_offset_entry_point (\d+)u', text)[1])
    return words, entry


def sample_edges(code, entry, fifo):
    """PIO OUT/autopull, SET X, JMP X--, two side-set pins; sample BCK rises."""
    pc, x, osr, used, word, data, previous_bck = entry, 0, 0, 32, 0, 0, 0
    edges = []
    # First SET is startup, not an audio sample. Stop after exactly all FIFO bits.
    for cycle in range(len(fifo) * 64 + 4):
        ins = code[pc]
        side, op, arg = (ins >> 11) & 3, ins >> 13, ins & 255
        bck, ws = side & 1, side >> 1
        next_pc = (pc + 1) % len(code)
        if op == 3:  # OUT PINS, 1, shift left, autopull at 32 bits
            assert arg == 1
            if used == 32:
                if word == len(fifo):
                    break
                osr, used = fifo[word], 0
                word += 1
            data, osr, used = osr >> 31, (osr << 1) & 0xffffffff, used + 1
        elif op == 7:  # SET X, immediate
            assert arg >> 5 == 1
            x = arg & 31
        elif op == 0:  # JMP X-- (decrement also when the branch is not taken)
            assert arg >> 5 == 2
            if x:
                next_pc = arg & 31
            x = (x - 1) & 0xffffffff
        else:
            raise AssertionError(f'unsupported opcode {ins:04x}')
        if cycle and bck and not previous_bck:
            edges.append((cycle, ws, data))
        previous_bck, pc = bck, next_pc
    assert len(edges) == len(fifo) * 32
    assert all(b[0] - a[0] == 2 for a, b in zip(edges, edges[1:]))
    return edges


def decode_fmt1(edges):
    result = []
    for start in range(0, len(edges), 32):
        frame = edges[start:start + 32]
        # PCM510x left-justified: MSB at WS transition, RIGHT=0, LEFT=1.
        assert [x[1] for x in frame] == [0] * 16 + [1] * 16
        halves = []
        for bits in (frame[:16], frame[16:]):
            value = 0
            for _, _, bit in bits:
                value = (value << 1) | bit
            halves.append(value)
        result.append((halves[1], halves[0]))
    return result


def decode_fmt0(edges):
    """PCM510x I2S: WS=0 left; new word MSB is one BCK after WS changes."""
    result = []
    for start in range(0, len(edges), 32):
        frame = edges[start:start + 32]
        # The last bit of each word carries the NEXT word's WS value.
        assert [x[1] for x in frame] == [1] * 15 + [0] * 16 + [1]
        halves = []
        for bits in (frame[:16], frame[16:]):
            value = 0
            for _, _, bit in bits:
                value = (value << 1) | bit
            halves.append(value)
        result.append((halves[1], halves[0]))
    return result


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--build', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    a = p.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    code, entry = instructions(a.build / 'audio_left_justified.pio.h', 'audio_left_justified')
    rng = random.Random(5100)
    pairs = [(l, r) for l in (0, 1, 0x7fff, 0x8000, 0xffff)
             for r in (0, 1, 0x7fff, 0x8000, 0xffff)]
    pairs += [(1 << n, 0xffff ^ (1 << n)) for n in range(16)]
    pairs += [(rng.randrange(65536), rng.randrange(65536)) for _ in range(1024)]
    fifo = [(r << 16) | l for l, r in pairs]
    assert decode_fmt1(sample_edges(code, entry, fifo)) == pairs
    old, old_entry = instructions(a.build / 'audio_i2s.pio.h', 'audio_i2s')
    try:
        decode_fmt1(sample_edges(old, old_entry, fifo))
    except AssertionError:
        pass
    else:
        raise AssertionError('negative control: I2S unexpectedly accepted as FMT=1')

    # Compile the actual helper, rather than repeating its conditional in Python.
    harness = a.out / 'pack.c'
    harness.write_text('#include <stdio.h>\n#include "ug_audio.h"\n'
                       'int main(void) { unsigned l,r; while(scanf("%u %u",&l,&r)==2) '
                       '{ uint32_t w=ug_audio_pack_frame((int16_t)l,(int16_t)r); '
                       'if(fwrite(&w,4,1,stdout)!=1) return 1; } return 0; }\n')
    exe = a.out / 'pack'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-DPG_AUDIO_FMT1=1',
                    '-I' + str(ROOT / 'sw/ultrags'),
                    '-I' + str(ROOT / 'tests/ultrags/unit/sdk_mock'),
                    str(harness), '-o', str(exe)], check=True)
    packed = subprocess.run([str(exe.resolve())], input=''.join(f'{l} {r}\n' for l, r in pairs).encode(),
                            capture_output=True, check=True).stdout
    native = list(struct.unpack('=' + 'I' * len(pairs), packed))
    assert decode_fmt1(sample_edges(code, entry, native)) == pairs

    linked = {}
    raw = struct.pack('<' + 'H' * len(code), *code)
    for mode in ('gus', 'adlib', 'ultrags'):
        name = f'pg-{mode}-multifw'
        data = (a.build / (name + '.bin')).read_bytes()
        flags = (a.build / 'CMakeFiles' / (name + '.dir') / 'flags.make').read_text()
        assert '-DPG_AUDIO_FMT1=1' in flags
        assert raw in data, f'{name}: left-justified instructions missing from linked image'
        linked[name] = hashlib.sha256(data).hexdigest()
    result = dict(status='HOST_PASS', hardware='REAL_PENDING', frames_per_path=len(pairs),
                  paths=['legacy FIFO', 'actual UltraGS pack helper'], pio_words=len(code),
                  instructions_per_frame=64, bck_per_frame=32,
                  negative_control='original I2S rejected by FMT=1 receiver', linked=linked)
    (a.out / 'waveform.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
