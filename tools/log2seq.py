#!/usr/bin/env python3
"""Convert a usbhook log (captured from Elgato Game Capture HD) into a C init sequence."""
import sys, re
lines = open(sys.argv[1]).read().splitlines()
out = []; prev_t = None; started = False
for ln in lines:
    p = ln.split()
    if len(p) < 2: continue
    t = float(p[0]); kind = p[1]
    if kind.startswith('CTRL'):
        started = True
        kv = dict(x.split('=', 1) for x in p[2:] if '=' in x)
        typ = int(kv['type'], 16); req = int(kv['req'], 16); val = int(kv['val'], 16); idx = int(kv['idx'], 16); n = int(kv['len'])
        data = p[-1] if (typ & 0x80) == 0 and n > 0 else ''
        if data.endswith('...'): sys.exit('truncated data in log')
        if not data.strip() or data in ('OUT', 'IN'): data = ''
        op = ('C', typ, req, val, idx, n, data)
    elif kind == 'SETALT' and started:
        op = ('A', int(p[2]), 0, 0, 0, 0, '')
    else:
        continue
    d = 0 if prev_t is None else max(0, int((t - prev_t) * 1e6)); prev_t = t
    out.append((d,) + op)
    if op[0] == 'A' and op[1] != 0: break   # streaming starts
print('// Auto-generated from a Game Capture HD USB trace by tools/log2seq.py')
print('#pragma once\n#include <stdint.h>')
print('typedef struct { uint32_t delay_us; char op; uint8_t type, req; uint16_t val, idx, len; const char *hex; } hd60s_op;')
print('static const hd60s_op HD60S_INIT[] = {')
for d, op, typ, req, val, idx, n, data in out:
    print(f'  {{{d}, \'{op}\', 0x{typ:02x}, 0x{req:02x}, 0x{val:04x}, 0x{idx:04x}, {n}, "{data}"}},')
print('};\n#define HD60S_INIT_COUNT (sizeof(HD60S_INIT)/sizeof(HD60S_INIT[0]))')
