#!/usr/bin/env python3
import os, re, subprocess, sys, difflib
import numpy as np
os.chdir('/opt/gt4gxm/gt4')
state, frames, part, name, others = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4], sys.argv[5]
T = np.dtype([('f', '<u4'), ('frame', '<u4'), ('at', '<u8'), ('hash', '<u8')])
old = np.fromfile(f'/tmp/tr/old.{state}.{frames}', T)
def functions(path):
    t = open(path).read(); out = {}
    for m in re.finditer(r'^u32 (f_[0-9A-F]{8})\(u32 e\) \{\n.*?^\}\n', t, re.S | re.M): out[m[1]] = m[0]
    return out
fast, keep = functions(f'/tmp/eft/{part}.cpp'), functions(f'/tmp/efk/{part}.cpp')
a, b = fast[name].split('\n'), keep[name].split('\n')
extra = []
for op, i1, i2, j1, j2 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
    if op == 'insert': extra += range(j1, j2)
    elif op != 'equal': print('odd:', op, a[i1:i2], b[j1:j2])
every = sorted(p[:-2] for p in os.listdir('ef_pc_keep') if p.endswith('.o'))
run_objs = [f'../gt4vita/build_x86/live_tr/{o}' for o in sorted(os.listdir('../gt4vita/build_x86/live_tr')) if o.endswith('.o')]
D = '/opt/gt4gxm/gt4vita'
def bad(left_out):
    left_out = set(left_out)
    text = '\n'.join(l for k, l in enumerate(b) if k not in left_out)
    base = fast if others == 'tr' else keep
    with open('/tmp/bis.cpp', 'w') as f: f.write('#include "functions.hpp"\n\nnamespace gen {\n' + ''.join(text if n == name else base[n] for n in base) + '}\n')
    subprocess.run(f'clang++ -std=gnu++20 -O0 -w -DPS2_HW -DPS2_GPU_VU -I{D}/core/runtime/include -I{D}/core/runtime/src -I{D}/core/recomp -I/tmp/efk -c /tmp/bis.cpp -o /tmp/bis.o'.split(), check=True)
    objs = ['/tmp/bis.o' if p == part else f'ef_pc_{others}/{p}.o' for p in every]
    subprocess.run(['clang++', '-fuse-ld=lld'] + run_objs + objs + ['-o', '/tmp/live_bisect', '-lEGL', '-lGLESv2', '-lpthread'], check=True)
    env = dict(os.environ, PS2_NO_VU_THREAD='1', PS2_TRACE='/tmp/tr/bis', PS2_TRACE_SAFE='1')
    subprocess.run(['timeout', '120', '/tmp/live_bisect', 'core.elf', 'gt4.iso', f'{state}.state', str(frames), '/tmp/hk/b', '1', 'null'], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    new = np.fromfile('/tmp/tr/bis', T); n = min(len(new), len(old))
    d = np.flatnonzero((new['f'][:n] != old['f'][:n]) | (new['at'][:n] != old['at'][:n]))
    return len(d) > 0 or len(new) + 64 < len(old)
always, c = [], extra
assert bad(c), 'not bad'
while len(c) > 1:
    h = c[:len(c) // 2]
    if bad(always + h): c = h
    else: always, c = always + h, c[len(c) // 2:]
print('missing:', b[c[0]])
print('\n'.join(('>>' if k == c[0] else '  ') + b[k] for k in range(max(0, c[0] - 22), c[0] + 8)))
