#!/usr/bin/env python3
import sys
import numpy as np
T = np.dtype([('f', '<u4'), ('frame', '<u4'), ('at', '<u8'), ('hash', '<u8')])
times = '--times' in sys.argv
if times: sys.argv.remove('--times')
a, b = (np.fromfile(p, T) for p in sys.argv[1:3])
n = min(len(a), len(b))
first = int(sys.argv[3]) if len(sys.argv) > 3 else 0
bad = (a['f'][:n] != b['f'][:n]) | (a['at'][:n] != b['at'][:n]) | (a['hash'][:n] != b['hash'][:n]) * (not times)
bad[:first] = False
k = np.flatnonzero(bad)
print(f'{len(a)} and {len(b)} calls; ' + (f'the same for {n}' if not len(k) else f'first difference at {k[0]} (frame {a["frame"][k[0]]}), {len(k)} in all'))
if len(k):
    for j in range(max(0, k[0] - 6), min(n, k[0] + 4)):
        print(j, *(f'{x["f"][j]:08X} {x["at"][j]} {x["hash"][j]:016X}' for x in (a, b)), '*' if bad[j] else '')
