#!/usr/bin/env python3
import os, subprocess, sys
import numpy as np
os.chdir('/opt/gt4gxm/gt4')
state, frames = sys.argv[1], int(sys.argv[2])
strict = set(sys.argv[3:])
parts = sorted(p[:-2] for p in os.listdir('ef_pc_tr') if p.startswith('part_') and p.endswith('.o'))
parts = [p for p in parts if p not in strict]
every = sorted(p[:-2] for p in os.listdir('ef_pc_keep') if p.endswith('.o'))
T = np.dtype([('f', '<u4'), ('frame', '<u4'), ('at', '<u8'), ('hash', '<u8')])
old = np.fromfile(f'/tmp/tr/old.{state}.{frames}', T)
run_objs = [f'../gt4vita/build_x86/live_tr/{o}' for o in sorted(os.listdir('../gt4vita/build_x86/live_tr')) if o.endswith('.o')]
def bad(fast):
    fast = set(fast)
    objs = [f'ef_pc_{"tr" if p in fast else "keep"}/{p}.o' for p in every]
    subprocess.run(['clang++', '-fuse-ld=lld' if os.path.exists('/usr/bin/ld.lld') else '-O0'] + run_objs + objs + ['-o', '/tmp/live_bisect', '-lEGL', '-lGLESv2', '-lpthread'], check=True)
    env = dict(os.environ, PS2_NO_VU_THREAD='1', PS2_TRACE='/tmp/tr/bis', PS2_TRACE_SAFE='1')
    subprocess.run(['timeout', '120', '/tmp/live_bisect', 'core.elf', 'gt4.iso', f'{state}.state', str(frames), '/tmp/hk/b', '1', 'null'], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    new = np.fromfile('/tmp/tr/bis', T)
    n = min(len(new), len(old))
    d = np.flatnonzero((new['f'][:n] != old['f'][:n]) | (new['at'][:n] != old['at'][:n]))
    r = len(d) > 0 or len(new) + 64 < len(old)
    print(len(fast), 'fast:', f'differs at {d[0] if len(d) else n}' if r else 'same', flush=True)
    return r
def search(candidates, always):
    while len(candidates) > 1:
        half = candidates[:len(candidates) // 2]
        if bad(always + half): candidates = half
        else: always, candidates = always + half, candidates[len(candidates) // 2:]
    return candidates[0]
guilty = []
while True:
    left = [p for p in parts if p not in guilty]
    if not bad(left): break
    g = search(left, [])
    guilty.append(g)
    print('guilty:', g, flush=True)
    if len(guilty) >= int(os.environ.get('MOST', '3')): break
print('all guilty parts:', *guilty)
