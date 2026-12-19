#!/usr/bin/env python3
import os, re, subprocess, sys
import numpy as np
os.chdir('/opt/gt4gxm/gt4')
state, frames, part = sys.argv[1], int(sys.argv[2]), sys.argv[3]
others = sys.argv[4] if len(sys.argv) > 4 else 'keep'
T = np.dtype([('f', '<u4'), ('frame', '<u4'), ('at', '<u8'), ('hash', '<u8')])
old = np.fromfile(f'/tmp/tr/old.{state}.{frames}', T)
def functions(path):
    t = open(path).read(); out = {}
    for m in re.finditer(r'^u32 (f_[0-9A-F]{8})\(u32 e\) \{\n.*?^\}\n', t, re.S | re.M): out[m[1]] = m[0]
    return out
fast, keep = functions(f'/tmp/eft/{part}.cpp'), functions(f'/tmp/efk/{part}.cpp')
names = [n for n in fast if n in keep]
every = sorted(p[:-2] for p in os.listdir('ef_pc_keep') if p.endswith('.o'))
run_objs = [f'../gt4vita/build_x86/live_tr/{o}' for o in sorted(os.listdir('../gt4vita/build_x86/live_tr')) if o.endswith('.o')]
D = '/opt/gt4gxm/gt4vita'
def bad(which):
    which = set(which)
    with open('/tmp/bis.cpp', 'w') as f:
        f.write('#include "functions.hpp"\n\nnamespace gen {\n' + ''.join((fast if n in which else keep)[n] for n in keep) + '}\n')
    subprocess.run(f'clang++ -std=gnu++20 -O0 -w -DPS2_HW -DPS2_GPU_VU -I{D}/core/runtime/include -I{D}/core/runtime/src -I{D}/core/recomp -I/tmp/efk -c /tmp/bis.cpp -o /tmp/bis.o'.split(), check=True)
    objs = ['/tmp/bis.o' if p == part else f'ef_pc_{others}/{p}.o' for p in every]
    subprocess.run(['clang++', '-fuse-ld=lld'] + run_objs + objs + ['-o', '/tmp/live_bisect', '-lEGL', '-lGLESv2', '-lpthread'], check=True)
    env = dict(os.environ, PS2_NO_VU_THREAD='1', PS2_TRACE='/tmp/tr/bis', PS2_TRACE_SAFE='1')
    subprocess.run(['timeout', '120', '/tmp/live_bisect', 'core.elf', 'gt4.iso', f'{state}.state', str(frames), '/tmp/hk/b', '1', 'null'], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    new = np.fromfile('/tmp/tr/bis', T); n = min(len(new), len(old))
    d = np.flatnonzero((new['f'][:n] != old['f'][:n]) | (new['at'][:n] != old['at'][:n]))
    r = len(d) > 0 or len(new) + 64 < len(old)
    print(len(which), 'fast:', f'differs at {d[0] if len(d) else n}' if r else 'same', flush=True)
    return r
always, c = [], names
assert bad(c)
while len(c) > 1:
    h = c[:len(c) // 2]
    if bad(always + h): c = h
    else: always, c = always + h, c[len(c) // 2:]
print('guilty:', c[0])
