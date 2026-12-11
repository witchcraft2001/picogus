#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Host check of sw/isa/pm_isa.pio (PicoMEM three-phase ISA front end).

Self-contained: parses the .pio source directly (no pioasm needed), encodes
the 16-bit words to count them, and runs a clock-accurate model of both state
machines against a three-phase bus model with a 2-clock input synchronizer
and a multiplexer settling time (one model tick = one PIO clock at the
integer divider 2, i.e. 2 sysclk = the RP2040 input synchronizer).

Instruction-clock evidence only: it does not model real 74LVC257 / 74CB3T3245
timing, the Sprinter's IOCHRDY sampling, or board skew. The Sprinter Turbo
limit (IOCHRDY must rise within ~105 ns of the strobe) is checked against the
nominal PIO clock only; the logic analyzer on real hardware decides.

The behavioural model does not skew GP18/19 against GP21 by the real 257
propagation, so on its own it would not notice a shortened AS=1 window. The
static settle rule (check_settle) does: every `in pins` after a mux phase
change must sample at least MIN_SETTLE_CLK PIO clocks later, minus the
synchronizer. The phantom margin itself must still be confirmed on the
analyzer (no IOCHRDY glitch and no extra capture during the other strobe's
address phase).
"""
import re, sys
from pathlib import Path

SRC = Path(__file__).resolve().parents[2] / 'sw/isa/pm_isa.pio'
DEFS = {'PM_AD0_PIN': 8, 'PM_IOR_PIN': 18, 'PM_IOW_PIN': 19, 'PM_RD_PIN': 20,
        'PM_AS_PIN': 21, 'PM_IOCHRDY_PIN': 22}
PIO_CLK_MHZ = 185.0  # integer divider 2 chosen in picogus.cpp (370 MHz / 2)
MUX_TPD_CLK = 3      # AS/RD pad -> muxed GP8..19 settled (74LVC257 + trace), ~16 ns
SYNC_CLK = 1         # RP2040 input synchronizer: 2 sysclk = 1 PIO clock at divider 2
MIN_SETTLE_CLK = 6   # >= 32 ns from a mux phase change to an `in pins` sample


def parse_programs(text):
    progs = {}
    cur = None
    for raw in text.splitlines():
        if raw.startswith('% c-sdk'):
            cur = None
            continue
        line = raw.split(';')[0].strip()
        if not line:
            continue
        m = re.match(r'\.program (\w+)', line)
        if m:
            cur = progs.setdefault(m[1], {'ins': [], 'labels': {}})
            continue
        if cur is None or line.startswith('.') or line.startswith('%') or line.startswith('}'):
            continue
        m = re.match(r'(\w+):\s*(.*)', line)
        while m and m[1] not in ('side',):
            cur['labels'][m[1]] = len(cur['ins'])
            line = m[2].strip()
            m = re.match(r'(\w+):\s*(.*)', line)
        if not line:
            continue
        cur['ins'].append(line)
    return progs


def decode(line):
    delay = 0
    side = None
    m = re.search(r'\[(\d+)\]', line)
    if m:
        delay = int(m[1]); line = line.replace(m[0], '')
    m = re.search(r'side\s+(0b[01]+|\d+)', line)
    if m:
        side = int(m[1], 0); line = line.replace(m[0], '')
    toks = [t for t in re.split(r'[\s,]+', line.strip()) if t]
    return toks, delay, side


class Prog:
    def __init__(self, p):
        self.labels = p['labels']
        self.ops = []
        for l in p['ins']:
            t, d, s = decode(l)
            self.ops.append((t, d, s))
        self.n = len(self.ops)


class SM:
    def __init__(self, bus, prog, name, in_thresh, out_thresh, shift_in_right=True):
        self.bus, self.p, self.name = bus, prog, name
        self.pc = 0
        self.x = 0
        self.isr = 0; self.isr_n = 0
        self.osr = 0; self.osr_n = 32  # empty
        self.in_thresh, self.out_thresh = in_thresh, out_thresh
        self.tx, self.rx = [], []
        self.delay = 0
        self.stalled_ins = False
        self.enabled = True
        self.cycles_trace = []

    def label(self, name):
        return self.p.labels[name]

    def step(self):
        b = self.bus
        if self.delay:
            self.delay -= 1
            return
        toks, delay, side = self.p.ops[self.pc]
        op = toks[0]
        adv = True
        if not getattr(self, '_side_done', False) and side is not None:
            b.set_side(side)
        self._side_done = True
        if op == 'wait':
            pol = int(toks[1]); pin = DEFS[toks[3]] if toks[3] in DEFS else int(toks[3])
            if b.sync_pin(pin) != pol:
                adv = False
        elif op == 'jmp':
            if toks[1] == 'pin':
                if b.sync_pin(DEFS['PM_AS_PIN']):
                    self.pc = self.label(toks[2]); self._finish(delay, jumped=True); return
            elif toks[1] == '!x':
                if self.x == 0:
                    self.pc = self.label(toks[2]); self._finish(delay, jumped=True); return
            else:
                self.pc = self.label(toks[1]); self._finish(delay, jumped=True); return
        elif op == 'set':
            if toks[1] == 'pins':
                b.set_iochrdy(int(toks[2]), self.name)
        elif op == 'nop':
            pass
        elif op == 'in':
            n = int(toks[2])
            if toks[1] == 'pins':
                val = b.sync_gpio_bits(8, n)
            else:
                val = 0
            # shift right: new bits enter at the top
            self.isr = ((self.isr >> n) | (val << (32 - n))) & 0xFFFFFFFF
            self.isr_n += n
            if self.isr_n >= self.in_thresh:
                if len(self.rx) >= 4:
                    adv = False
                    self.isr = (self.isr << n) & 0xFFFFFFFF  # undo; retry
                    self.isr_n -= n
                else:
                    self.rx.append(self.isr); self.isr = 0; self.isr_n = 0
        elif op == 'out':
            n = int(toks[2])
            if self.osr_n >= self.out_thresh:
                if not self.tx:
                    adv = False
                else:
                    self.osr = self.tx.pop(0); self.osr_n = 0
            if adv:
                val = self.osr & ((1 << n) - 1) if n < 32 else self.osr
                self.osr = (self.osr >> n) & 0xFFFFFFFF if n < 32 else 0
                self.osr_n += n
                dst = toks[1]
                if dst == 'x': self.x = val
                elif dst == 'null': pass
                elif dst == 'pins': b.sm_out_pins(val)
                elif dst == 'pindirs': b.sm_out_dirs(val)
                if self.osr_n >= self.out_thresh and self.tx:
                    self.osr = self.tx.pop(0); self.osr_n = 0  # autopull refill
        else:
            raise SystemExit(f'unsupported {op}')
        if adv:
            self.pc += 1
            if self.pc >= self.p.n:
                self.pc = 0
            self._finish(delay)

    def _finish(self, delay, jumped=False):
        self._side_done = False
        self.delay = delay


class Bus:
    """Pin model. sync history provides the 2-clock input synchronizer."""
    def __init__(self):
        self.t = 0
        # external (host) side
        self.addr = 0          # 16-bit address (A0..A15)
        self.a1619 = 0         # A16..A19
        self.strobes = 0xF     # MR MW IOR IOW, active low, bit0=MR..bit3=IOW
        self.host_data = 0xFF  # data driven by host (IOW)
        self.host_drives = False
        self.aen_n = 1
        # card side
        self.AS = 0; self.RD = 1
        self.AS_pin = 0; self.RD_pin = 1
        self.AS_pend = []  # (t_effective, value) mux settling
        self.RD_pend = []
        self.AS_eff = 0; self.RD_eff = 1
        self.iochrdy = 0
        self.out_latch = 0xFF; self.dirs = 0x00
        self.hist = [0] * 4
        self.iochrdy_set = {}
        self.iochrdy_rise = None
        self.log = []

    def set_side(self, v):
        # side-set bit1 = AS (GP21), bit0 = RD (GP20)
        self.AS = (v >> 1) & 1; self.RD = v & 1
        self.AS_pin, self.RD_pin = self.AS, self.RD   # GP20/GP21 pads follow at once
        self.AS_pend.append((self.t + MUX_TPD_CLK, self.AS, self.RD))

    def set_iochrdy(self, v, who):
        if v != self.iochrdy:
            self.iochrdy = v
            self.log.append((self.t, f'IOCHRDY={v} by {who}'))
            if v: self.iochrdy_rise = self.t

    def sm_out_pins(self, v): self.out_latch = v & 0xFF
    def sm_out_dirs(self, v): self.dirs = v & 0xFF

    def tick(self):
        self.t += 1
        while self.AS_pend and self.AS_pend[0][0] <= self.t:
            _, a, r = self.AS_pend.pop(0)
            self.AS_eff, self.RD_eff = a, r
        self.hist = [self.gpio_vector()] + self.hist[:3]

    def card_bits(self):
        return (self.out_latch if True else 0)

    def gpio_vector(self):
        v = 0
        # GP8..15: by phase
        if self.RD_eff == 0:
            d = self.host_data if self.host_drives else 0xFF
            drv = self.dirs
            d = (d & ~drv & 0xFF) | (self.out_latch & drv)
            bits = d
        elif self.AS_eff == 0:
            bits = self.addr & 0xFF
        else:
            bits = (self.addr >> 8) & 0xFF
        v |= bits << 8
        # GP16..19
        if self.AS_eff == 0:
            v |= self.strobes << 16
        else:
            v |= (self.a1619 & 0xF) << 16
        v |= self.RD_pin << 20 | self.AS_pin << 21 | self.iochrdy << 22
        v |= self.aen_n << 1
        return v

    def sync_pin(self, pin):
        return (self.hist[SYNC_CLK] >> pin) & 1   # synchronizer-delayed sample

    def sync_gpio_bits(self, base, n):
        return (self.hist[SYNC_CLK] >> base) & ((1 << n) - 1)


def shift_config(text, name):
    """Autopush/autopull thresholds from <name>_program_init in the .pio."""
    body = re.search(rf'{name}_program_init\(.*?\n\}}', text, re.S)[0]
    push = int(re.search(r'sm_config_set_in_shift\(&c,\s*true,\s*true,\s*(\d+)\)', body)[1])
    pull = int(re.search(r'sm_config_set_out_shift\(&c,\s*true,\s*true,\s*(\d+)\)', body)[1])
    return push, pull


def run_cycles(cycles, core_latency=40, hold_clks=14, gap_clks=6):
    """Run host cycles back to back on one bus. Each cycle is a dict:
    kind ('iow'/'ior'), addr, data, a1619, owned, value. Core 0 answers every
    captured word after core_latency clocks, as picogus.cpp does."""
    text = SRC.read_text()
    progs = parse_programs(text)
    bus = Bus()
    sms = {'iow': SM(bus, Prog(progs['pm_iow']), 'iow', *shift_config(text, 'pm_iow')),
           'ior': SM(bus, Prog(progs['pm_ior']), 'ior', *shift_config(text, 'pm_ior'))}
    for _ in range(40):                       # start-up: both SMs reach idle
        bus.tick(); sms['iow'].step(); sms['ior'].step()
    results = []
    for cyc in cycles:
        kind = cyc['kind']; sm = sms[kind]; other = sms['ior' if kind == 'iow' else 'iow']
        other_rx = len(other.rx)
        bus.addr = cyc['addr']; bus.a1619 = cyc.get('a1619', 0)
        t_fall = bus.t + gap_clks
        state, popped, verdict_at, sent, t_end = 'pre', None, None, False, None
        log_from = len(bus.log)
        r = {'kind': kind}
        for _ in range(4000):
            bus.tick()
            if state == 'pre' and bus.t >= t_fall:
                bus.strobes = 0xF & ~(1 << (3 if kind == 'iow' else 2))
                bus.host_drives = (kind == 'iow'); bus.host_data = cyc.get('data', 0)
                state = 'low'; r['t_fall'] = bus.t
            if state == 'low' and bus.iochrdy == 0 and bus.t >= t_fall + hold_clks:
                bus.strobes = 0xF; bus.host_drives = False
                r['data_on_bus_at_rise'] = (bus.gpio_vector() >> 8) & 0xFF
                state = 'high'; t_end = bus.t
            sms['iow'].step(); sms['ior'].step()
            if sm.rx and popped is None:
                popped = sm.rx.pop(0); r['word'] = popped; verdict_at = bus.t + core_latency
            if popped is not None and not sent and bus.t >= verdict_at:
                if not cyc.get('owned'):
                    sm.tx.append(0)
                elif kind == 'iow':
                    sm.tx.extend([0xFFFFFFFF, 0])
                else:
                    sm.tx.extend([0xFFFFFFFF, 0xFF00 | cyc.get('value', 0x42)])
                sent = True
            if state == 'high' and bus.t > t_end + 30:
                break
        r['iochrdy_first_rise_clk'] = next((t - r['t_fall'] for t, m in bus.log[log_from:]
                                            if 'IOCHRDY=1' in m and 't_fall' in r), None)
        r['iochrdy_final'] = bus.iochrdy
        r['end_state'] = (bus.AS_eff, bus.RD_eff, bus.dirs)
        r['spurious_other_rx'] = len(other.rx) - other_rx
        results.append(r)
    return results


def run_cycle(kind, addr, data, a1619, core_latency, owned, hold_clks=14, value=0x42):
    return run_cycles([dict(kind=kind, addr=addr, data=data, a1619=a1619, owned=owned,
                            value=value)], core_latency, hold_clks)[0]


OPCLASS = {'jmp': 0, 'wait': 1, 'in': 2, 'out': 3, 'push': 4, 'pull': 4, 'mov': 5, 'nop': 5, 'irq': 6, 'set': 7}


def check_header(header, progs):
    """Cross-check the model's reading of the source against pioasm output:
    same word count, opcode class, side-set value and delay per instruction."""
    text = Path(header).read_text()
    bad = []
    for name, p in progs.items():
        body = re.search(rf'{name}_program_instructions\[\]\s*=\s*\{{(.*?)\}};', text, re.S)[1]
        words = [int(w, 16) for w in re.findall(r'0x([0-9a-fA-F]{4})', body)]
        if len(words) != len(p['ins']):
            bad.append(f'{name}: {len(words)} words in header, {len(p["ins"])} in model')
            continue
        for i, (w, line) in enumerate(zip(words, p['ins'])):
            toks, delay, side = decode(line)
            ds = (w >> 8) & 31
            hw_side = (ds >> 2) & 3 if ds & 16 else None
            if w >> 13 != OPCLASS[toks[0]] or (ds & 3) != delay or hw_side != side:
                bad.append(f'{name}[{i}] {w:04x} != "{line}"')
    for b in bad:
        print('FAIL header ' + b)
    if not bad:
        print(f'PASS generated header {header} matches the modelled source')
    return not bad


def check_settle(progs):
    """Static design rule on the straight-line capture code: clocks from the
    instruction that changes the mux phase (side-set) to the next `in pins`."""
    ok = True
    for name, p in progs.items():
        ops = [decode(l) for l in p['ins']]
        last_side = None   # index of the last phase change on the straight path
        for j, (toks, delay, side) in enumerate(ops):
            if toks[0] == 'wait':
                last_side = None          # cycle start: idle phase has long settled
            if toks[0] == 'in' and toks[1] == 'pins' and last_side is not None:
                clocks = sum(1 + ops[m][1] for m in range(last_side, j)) - SYNC_CLK
                good = clocks >= MIN_SETTLE_CLK
                print(('PASS ' if good else 'FAIL ') +
                      f'{name}[{j}] "{p["ins"][j]}": {clocks} clk = {clocks*1000/PIO_CLK_MHZ:.0f} ns after the phase change')
                ok &= good
            if side is not None:
                last_side = j
    return ok


def kind_label(r):
    return r['kind'].upper()


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument('--header', help='pioasm output (build/<tree>/pm_isa.pio.h) to cross-check')
    args = ap.parse_args()
    progs = parse_programs(SRC.read_text())
    n_iow, n_ior = len(progs['pm_iow']['ins']), len(progs['pm_ior']['ins'])
    print(f'pm_iow={n_iow} words, pm_ior={n_ior} words, total={n_iow+n_ior} (budget 32)')
    assert n_iow + n_ior <= 32
    period_ns = 1000.0 / PIO_CLK_MHZ
    ok = check_settle(progs)

    def check(name, cond, extra=''):
        nonlocal ok
        print(('PASS ' if cond else 'FAIL ') + name + (' ' + extra if extra else ''))
        ok &= bool(cond)

    # IOW owned, address 0x2A5 (A18/A19 = 0 so the idle IOR SM sees phantoms)
    for a1619 in (0x0, 0x4, 0x8, 0xC):
        r = run_cycle('iow', 0x02A5, 0x5A, a1619, core_latency=40, owned=True)
        w = r.get('word')
        check(f'{kind_label(r)} cycle captured (one RX word)', w is not None)
        w = w or 0
        port = (w >> 8) & 0x3FF; d = w >> 24
        check(f'IOW 02A5 A16-19={a1619:x}: word decodes to port/data',
              port == 0x2A5 and d == 0x5A, f'port={port:03x} data={d:02x} word={w:08x}')
        check(f'IOW A16-19={a1619:x}: no phantom capture on the IOR SM', r['spurious_other_rx'] == 0)
        check(f'IOW A16-19={a1619:x}: IOCHRDY released at the end', r['iochrdy_final'] == 0)
        lat = r['iochrdy_first_rise_clk']
        check(f'IOW A16-19={a1619:x}: WAIT raised <105 ns after strobe',
              lat is not None and lat * period_ns < 105, f'{lat} clk = {lat*period_ns:.0f} ns' if lat else '')
    # IOR owned
    for a1619 in (0x0, 0x4, 0x8, 0xC):
        r = run_cycle('ior', 0x0388, 0, a1619, core_latency=40, owned=True, value=0xA5)
        w = r.get('word')
        check(f'{kind_label(r)} cycle captured (one RX word)', w is not None)
        w = w or 0
        # decoded exactly as picogus.cpp handle_ior (UG_ISA_PM) does
        check(f'IOR 0388 A16-19={a1619:x}: word', ((w >> 16) & 0x3FF) == 0x388, f'word={w:08x}')
        check(f'IOR A16-19={a1619:x}: byte on the bus when /IOR rises',
              r.get('data_on_bus_at_rise') == 0xA5, f"got {r.get('data_on_bus_at_rise')}")
        check(f'IOR A16-19={a1619:x}: tri-state + idle mux after', r['end_state'] == (0, 1, 0), str(r['end_state']))
        check(f'IOR A16-19={a1619:x}: no phantom on the IOW SM', r['spurious_other_rx'] == 0)
        lat = r['iochrdy_first_rise_clk']
        check(f'IOR A16-19={a1619:x}: WAIT <105 ns', lat is not None and lat * period_ns < 105,
              f'{lat*period_ns:.0f} ns' if lat else '')
    # foreign cycles: just released
    r = run_cycle('ior', 0x0123, 0, 0, core_latency=40, owned=False)
    check('IOR foreign: released, nothing driven', r['iochrdy_final'] == 0 and r['end_state'] == (0, 1, 0))
    r = run_cycle('iow', 0x0123, 0x11, 0, core_latency=40, owned=False)
    check('IOW foreign: released', r['iochrdy_final'] == 0 and r['end_state'] == (0, 1, 0))
    # back to back, mixed ownership and both strobes, short host gaps
    seq = [dict(kind='iow', addr=0x2A0, data=0x11, a1619=0, owned=True),
           dict(kind='ior', addr=0x2A1, a1619=0, owned=True, value=0x5C),
           dict(kind='iow', addr=0x3F8, data=0x22, a1619=0xC, owned=False),
           dict(kind='ior', addr=0x1D0, a1619=0, owned=True, value=0xDD),
           dict(kind='ior', addr=0x060, a1619=0, owned=False),
           dict(kind='iow', addr=0x389, data=0x33, a1619=0, owned=True)]
    for gap in (2, 6):
        rs = run_cycles(seq, gap_clks=gap)
        for i, (c, r) in enumerate(zip(seq, rs)):
            w = r.get('word')
            if c['kind'] == 'iow':
                good = w is not None and ((w >> 8) & 0x3FF) == c['addr'] and (w >> 24) == c['data']
            else:
                good = w is not None and ((w >> 16) & 0x3FF) == c['addr'] and \
                       (not c['owned'] or r.get('data_on_bus_at_rise') == c['value'])
            good &= r['iochrdy_final'] == 0 and r['spurious_other_rx'] == 0 and r['end_state'] == (0, 1, 0)
            check(f"back-to-back gap={gap} #{i} {c['kind'].upper()} {c['addr']:03x}", good,
                  f"word={w if w is None else hex(w)}")
    if args.header:
        ok &= check_header(args.header, progs)
    print('OK' if ok else 'FAILED')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
