#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the actual standalone generator, its PIO framing and linked isolation."""
import argparse
import hashlib
import importlib.util
import json
import re
import struct
import subprocess
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--build', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    a = p.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    harness = a.out / 'tone-host.c'
    harness.write_text('#include <stdint.h>\n#include <stdio.h>\n'
                       'uint32_t pg_audio_test_frame(uint32_t,uint32_t*);\n'
                       'int main(void) { uint32_t phase=0; for(uint32_t i=0;i<7*48000;i++) '
                       '{ uint32_t w=pg_audio_test_frame(i,&phase); '
                       'if(fwrite(&w,4,1,stdout)!=1) return 1; } return 0; }\n')
    exe = a.out / 'tone-host'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1',
                    '-fsanitize=undefined', '-fno-sanitize-recover=all',
                    '-DPG_AUDIO_TEST_HOST=1', str(ROOT / 'sw/audio/audio_test_tone.c'),
                    str(harness), '-o', str(exe)], check=True)
    raw = subprocess.check_output([str(exe.resolve())])
    words = list(struct.unpack('=' + 'I' * (7 * 48000), raw))
    pairs = [(w & 65535, w >> 16) for w in words]
    signed = lambda x: x if x < 32768 else x - 65536
    segments = [(0, 96000, 0, 100), (96000, 192000, 1, 100),
                (192000, 288000, 0, 1000)]
    for begin, end, channel, hz in segments:
        samples = [signed(x[channel]) for x in pairs[begin:end]]
        # At 1 kHz the 48 samples/cycle need not land on the LUT's exact peak.
        assert 8000 <= max(samples) <= 8192 and -8192 <= min(samples) <= -8000
        rising = sum(x <= 0 < y for x, y in zip(samples, samples[1:]))
        assert abs(rising - hz * 2) <= 1, (begin, rising, hz)
        if begin < 192000:
            assert all(x[1 - channel] == 0 for x in pairs[begin:end])
        else:
            assert all(l == r for l, r in pairs[begin:end])
    assert all(w == 0 for w in words[288000:])

    spec = importlib.util.spec_from_file_location('audio_format', ROOT / 'tools/ultrags/audio-format-check.py')
    model = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(model)
    flags = (a.build / 'CMakeFiles/pg-ultrags.dir/flags.make').read_text()
    fmt1 = '-DPG_AUDIO_FMT1=1' in flags
    name = 'audio_left_justified' if fmt1 else 'audio_i2s'
    decode = model.decode_fmt1 if fmt1 else model.decode_fmt0
    wrong_decode = model.decode_fmt0 if fmt1 else model.decode_fmt1
    code, entry = model.instructions(a.build / (name + '.pio.h'), name)
    for start in (0, 48000, 96000, 144000, 192000, 240000, 288000):
        edges = model.sample_edges(code, entry, words[start:start + 256])
        assert decode(edges) == pairs[start:start + 256]
        try:
            wrong_decode(edges)
        except AssertionError:
            pass
        else:
            raise AssertionError('opposite serial format unexpectedly accepted')
    data = (a.build / 'pg-ultrags.bin').read_bytes()
    assert struct.pack('<' + 'H' * len(code), *code) in data
    assert '-DPG_AUDIO_TEST_TONE=1' in flags
    cache = (a.build / 'CMakeCache.txt').read_text()
    cached_fmt = re.search(r'^PG_AUDIO_FMT1:BOOL=(.+)$', cache, re.M)[1].upper()
    assert fmt1 == (cached_fmt in ('ON', '1', 'YES', 'TRUE', 'Y'))
    nm = re.search(r'^CMAKE_NM:FILEPATH=(.+)$', (a.build / 'CMakeCache.txt').read_text(), re.M)[1]
    symbols = subprocess.check_output([nm, '-C', str(a.build / 'pg-ultrags.elf')], text=True)
    for unused in ('play_ultrags', 'ug_psram_init', 'psram_spi_init_clkdiv',
                   'loadSettings', 'ug_pm_isa_init', 'overclock_370mhz'):
        assert not any(line.split()[-1] in (unused, unused + '()')
                       for line in symbols.splitlines() if line.split()), unused
    with wave.open(str(a.out / 'tone-expected.wav'), 'wb') as wav:
        wav.setparams((2, 2, 48000, 0, 'NONE', 'not compressed'))
        wav.writeframes(b''.join(struct.pack('<HH', l, r) for l, r in pairs))
    result = dict(generator_ubsan='PASS', frames=7 * 48000, channels_and_frequencies='PASS',
                  pio_decoded_frames=7 * 256, linked_isolation='PASS',
                  format='Left-Justified' if fmt1 else 'I2S', FMT=int(fmt1),
                  clock_sys_hz=125000000, hardware='REAL_PENDING',
                  sha256=hashlib.sha256((a.build / 'pg-ultrags.uf2').read_bytes()).hexdigest())
    (a.out / 'tone-check.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
