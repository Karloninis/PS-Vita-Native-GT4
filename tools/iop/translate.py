#!/usr/bin/env python3
import sys
import numpy as np

out_path, seen_paths = sys.argv[1], sys.argv[2:]
N = 512 * 1024
ran, entered, shares, ram = np.zeros(N), np.zeros(N), [], None
for p in seen_paths:
    a = np.fromfile(p, np.uint32)
    r, e, m = a[:N].astype(float), a[N:2 * N].astype(float), a[2 * N:3 * N]
    if ram is None: ram = m.copy()
    used = r > 0
    old = ran > 0
    if ((m != ram) & used & old).any(): sys.exit('%s: other code in the same place' % p)
    ram = np.where(used, m, ram)
    ran += r; entered += e; shares.append(r / r.sum())
share = np.max(shares, axis=0)
word = lambda a: int(ram[a >> 2])
did = lambda a: 0 <= a < 2 << 20 and ran[a >> 2] > 0

HLE = 0x3F
BRANCH = {1, 4, 5, 6, 7}
LOADS = {0x20: 'LB', 0x21: 'LH', 0x22: 'LWL', 0x23: 'LW', 0x24: 'LBU', 0x25: 'LHU', 0x26: 'LWR'}
STORES = {0x28: 'SB', 0x29: 'SH', 0x2A: 'SWL', 0x2B: 'SW', 0x2E: 'SWR'}

class I:
    def __init__(s, a):
        w = word(a); s.a = a; s.w = w; s.op = w >> 26; s.rs = w >> 21 & 31; s.rt = w >> 16 & 31; s.rd = w >> 11 & 31; s.sa = w >> 6 & 31; s.fn = w & 63
        s.im = w & 0xFFFF; s.si = s.im - 65536 if s.im & 0x8000 else s.im
        s.to = (a + 4 + s.si * 4) & 0x1FFFFF
        s.far = (w & 0x3FFFFFF) << 2 & 0x1FFFFF
    def branch(s): return s.op in BRANCH
    def jump(s): return s.op in (2, 3)
    def by_register(s): return s.op == 0 and s.fn in (8, 9)
    def control(s): return s.branch() or s.jump() or s.by_register()
    def plain(s):
        if s.op == 0: return s.fn in (0, 2, 3, 4, 6, 7, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x18, 0x19, 0x1A, 0x1B) or 0x20 <= s.fn <= 0x27 or s.fn in (0x2A, 0x2B)
        return 8 <= s.op <= 0x0F or s.op in LOADS or s.op in STORES or s.op == 0x2F

def through(a):
    n = 0
    while n < 4 and word(a) >> 26 == 2 and not (word(a + 4) >> 26 not in (9,) or (word(a + 4) >> 16 & 31)): a = I(a).far; n += 1
    return a, n

starts = set()
for k in np.nonzero(ran)[0]:
    i = I(int(k) * 4)
    if i.op == 3:
        t, _ = through(i.far)
        if word(t) >> 26 != HLE: starts.add(t)
returns = {int(k) * 4 + 8 for k in np.nonzero(ran)[0] if (lambda i: i.op == 3 or i.op == 0 and i.fn == 9 or i.op == 1 and i.rt & 0x1E == 0x10)(I(int(k) * 4))}

def body(start):
    todo, seen = [start], set()
    while todo:
        a = todo.pop()
        while a not in seen and did(a):
            seen.add(a); i = I(a)
            if not i.control(): a += 4; continue
            if did(a + 4): seen.add(a + 4)
            if i.branch():
                todo.append(i.to)
                if i.op == 4 and i.rs == i.rt: break
                a += 8
            elif i.op == 3 or i.op == 0 and i.fn == 9: a += 8
            elif i.op == 2:
                if i.far in starts: break
                todo.append(i.far); break
            else: break
    return seen

bodies = {s: body(s) for s in starts if did(s)}
covered = set().union(*bodies.values()) if bodies else set()
for k in np.nonzero(entered)[0]:
    a = int(k) * 4
    if a not in covered and a not in returns and word(a) >> 26 != HLE:
        starts.add(a); bodies[a] = body(a); covered |= bodies[a]
weight = {s: sum(share[a >> 2] for a in b) for s, b in bodies.items()}
hot = [s for s in sorted(bodies, key=lambda s: -weight[s]) if weight[s] > 0.0002]
print('%d functions ran, %d of them are translated: %.2f%% of all instructions; %d words' % (len(bodies), len(hot), 100 * sum(ran[a >> 2] for a in set().union(*[bodies[s] for s in hot])) / ran.sum(), len(set().union(*[bodies[s] for s in hot]))))
hotset = set(hot)

def R(n): return 'R(%d)' % n if n else '0u'
def put(n, e): return 'R(%d) = %s;' % (n, e) if n else ''

def plain(i, after, count):
    o, f = i.op, i.fn
    if o == 0:
        a, b = R(i.rs), R(i.rt)
        if i.w == 0: return ''
        if f == 0: return put(i.rd, '%s << %d' % (b, i.sa) if i.sa else b)
        if f == 2: return put(i.rd, '%s >> %d' % (b, i.sa) if i.sa else b)
        if f == 3: return put(i.rd, '(u32)((s32)%s >> %d)' % (b, i.sa))
        if f == 4: return put(i.rd, '%s << (%s & 31u)' % (b, a))
        if f == 6: return put(i.rd, '%s >> (%s & 31u)' % (b, a))
        if f == 7: return put(i.rd, '(u32)((s32)%s >> (%s & 31u))' % (b, a))
        if f == 0x0F: return ''
        if f == 0x10: return put(i.rd, 'HI')
        if f == 0x11: return 'HI = %s;' % a
        if f == 0x12: return put(i.rd, 'LO')
        if f == 0x13: return 'LO = %s;' % a
        if f == 0x18: return '{ const s64 p = (s64)(s32)%s * (s32)%s; LO = (u32)p; HI = (u32)((u64)p >> 32); }' % (a, b)
        if f == 0x19: return '{ const u64 p = (u64)%s * %s; LO = (u32)p; HI = (u32)(p >> 32); }' % (a, b)
        if f == 0x1A: return 'divide(%s, %s);' % (a, b)
        if f == 0x1B: return 'divide_unsigned(%s, %s);' % (a, b)
        if f in (0x20, 0x21): return put(i.rd, a if not i.rt else b if not i.rs else '%s + %s' % (a, b))
        if f in (0x22, 0x23): return put(i.rd, '%s - %s' % (a, b))
        if f == 0x24: return put(i.rd, '%s & %s' % (a, b))
        if f == 0x25: return put(i.rd, a if not i.rt else b if not i.rs else '%s | %s' % (a, b))
        if f == 0x26: return put(i.rd, '%s ^ %s' % (a, b))
        if f == 0x27: return put(i.rd, '~(%s | %s)' % (a, b))
        if f == 0x2A: return put(i.rd, '(s32)%s < (s32)%s ? 1u : 0u' % (a, b))
        if f == 0x2B: return put(i.rd, '%s < %s ? 1u : 0u' % (a, b))
    a = R(i.rs); s = '0x%Xu' % (i.si & 0xFFFFFFFF)
    if o in (8, 9): return put(i.rt, s if not i.rs else a if not i.si else '%s + %s' % (a, s))
    if o == 10: return put(i.rt, '(s32)%s < %d ? 1u : 0u' % (a, i.si))
    if o == 11: return put(i.rt, '%s < %s ? 1u : 0u' % (a, s))
    if o == 12: return put(i.rt, '%s & 0x%Xu' % (a, i.im))
    if o == 13: return put(i.rt, '%s | 0x%Xu' % (a, i.im) if i.rs else '0x%Xu' % i.im)
    if o == 14: return put(i.rt, '%s ^ 0x%Xu' % (a, i.im))
    if o == 15: return put(i.rt, '0x%Xu' % (i.im << 16))
    at = '%s + %s' % (a, s) if i.rs and i.si else a if i.rs else s
    if o in LOADS:
        if i.rs == 29: return '%s_STACK(%d, %d);' % (LOADS[o], i.rt, i.si) if i.rt else ''
        return '%s(%d, %s, 0x%Xu, %s, %d);' % (LOADS[o], i.rt, at, i.a, after, count)
    if o in STORES:
        if i.rs == 29: return '%s_STACK(%s, %d);' % (STORES[o], R(i.rt), i.si)
        return '%s(%s, %s, 0x%Xu, %s, %d);' % (STORES[o], R(i.rt), at, i.a, after, count)
    return ''

labels_of, words_of = {}, {}
def function(start):
    code = bodies[start]; heads = {start}; used = set(code); L = []
    entries = {start}
    for a in sorted(code):
        i = I(a)
        if i.branch(): heads |= {i.to, a + 8}
        elif i.op == 2: heads |= {i.far}
        elif i.op == 3 or i.op == 0 and i.fn == 9: heads |= {a + 8}; entries |= {a + 8}
        if (i.branch() or i.op == 2) and (i.to if i.branch() else i.far) <= a and (i.to if i.branch() else i.far) in code: entries.add(i.to if i.branch() else i.far)
        if entered[a >> 2] >= 8 and a - 4 not in code: entries.add(a)
    static = {I(a).to for a in code if I(a).branch()} | {I(a).far for a in code if I(a).op == 2}
    for a in code:
        if entered[a >> 2] >= 8 and a not in static and not I(a - 4).control(): entries.add(a); heads.add(a)
    entries = {a for a in entries if a in code and not (a - 4 in code and I(a - 4).control() and a not in heads)}
    heads |= entries
    order = [start] + sorted(entries - {start}); labels_of[start] = order
    def leave(a, n):
        n = ('LEFT -= %d; ' % n) if n else ''
        if a in code: return '%s%sgoto L_%05X;' % (n, '' , a)
        return '%sreturn GO(0x%Xu);' % (n, a)
    L.append('static bool f_%05X(u32 at) {' % start)
    L.append('    switch (at) {')
    for k, a in enumerate(order): L.append('    case %d: goto %s_%05X;' % (k, 'S' if k == 0 else 'L', a))
    L.append('    default: __builtin_unreachable();'); L.append('    }')
    L.append('S_%05X:' % start); L.append('    if (LEFT <= 0) [[unlikely]] return LATE(0x%Xu);' % start)
    blocks = sorted(h for h in heads if h in code)
    done = set()
    if blocks[0] != start: L.append('    goto L_%05X;' % start)
    for k, h in enumerate(blocks):
        L.append('L_%05X:' % h); a, n = h, 0
        while True:
            if a not in code: L.append('    ' + leave(a, n)); break
            if a in heads and a != h: L.append('    ' + leave(a, n)); break
            i = I(a)
            if not i.control():
                if not i.plain(): L.append('    LEFT -= %d; return GO(0x%Xu);' % (n, a)) ; break
                n += 1; t = plain(i, '0x%Xu' % (a + 4), n)
                if t: L.append('    ' + t)
                a += 4; continue
            d = I(a + 4) if a + 4 in code else None
            if d is None or d.control() or not d.plain(): L.append('    LEFT -= %d; return GO(0x%Xu);' % (n, a)); break
            n += 2
            back = lambda t: 'if (LEFT <= 0) [[unlikely]] return LATE(0x%Xu); ' % t if t <= a else ''
            if i.branch():
                x, y = R(i.rs), R(i.rt)
                link = i.op == 1 and i.rt & 0x1E == 0x10
                c = {4: '%s == %s' % (x, y), 5: '%s != %s' % (x, y), 6: '(s32)%s <= 0' % x, 7: '(s32)%s > 0' % x}.get(i.op) or ('(s32)%s >= 0' % x if i.rt & 1 else '(s32)%s < 0' % x)
                always = i.op == 4 and i.rs == i.rt
                if link: L.append('    LEFT -= %d; return GO(0x%Xu);' % (n - 2, a)); break
                if always:
                    t = plain(d, '0x%Xu' % i.to, n)
                    L.append('    %s %s%s' % (t, 'LEFT -= %d; ' % n, back(i.to) + (leave(i.to, 0)))); break
                t = plain(d, '(t ? 0x%Xu : 0x%Xu)' % (i.to, a + 8), n)
                L.append('    { const bool t = %s; %s LEFT -= %d;' % (c, t, n))
                L.append('    if (t) { %s%s } }' % (back(i.to), leave(i.to, 0)))
                a += 8; n = 0
                L.append('    ' + leave(a, 0)); break
            if i.op == 2:
                t = plain(d, '0x%Xu' % i.far, n)
                if i.far in code: L.append('    %s LEFT -= %d; %s%s' % (t, n, back(i.far), leave(i.far, 0)))
                elif i.far in hotset: L.append('    %s LEFT -= %d; return f_%05X(0);' % (t, n, i.far))
                else: L.append('    %s LEFT -= %d; return GO(0x%Xu);' % (t, n, i.far))
                break
            if i.op == 3:
                t = plain(d, '0x%Xu' % i.far, n); to, more = through(i.far); ret = a + 8
                L.append('    R(31) = 0x%Xu; %s LEFT -= %d;' % (ret, t, n + 2 * more))
                x = i.far
                for _ in range(more): used.add(x); used.add(x + 4); x = I(x).far
                if word(to) >> 26 == HLE:
                    used.add(to)
                    L.append('    if (OUTSIDE(0x%Xu, 0x%Xu)) return true;' % (ret, word(to) & 0x3FFFFFF))
                    L.append('    if (PC != 0x%Xu) [[unlikely]] return false;' % ret)
                elif to in hotset:
                    L.append('    if (f_%05X(0)) [[unlikely]] return true;' % to)
                    L.append('    if (PC != 0x%Xu) [[unlikely]] return false;' % ret)
                else: L.append('    return GO(0x%Xu);' % to); break
                L.append('    ' + leave(ret, 0)); break
            t = plain(d, 't', n); ret = a + 8
            if i.fn == 8: L.append('    { const u32 t = %s; %s LEFT -= %d; return GO(t); }' % (R(i.rs), t, n)); break
            L.append('    { const u32 t = %s; %s %s LEFT -= %d;' % (R(i.rs), put(i.rd, '0x%Xu' % ret), t, n))
            L.append('    if (CALL(t)) [[unlikely]] return true; }')
            L.append('    if (PC != 0x%Xu) [[unlikely]] return false;' % ret)
            L.append('    ' + leave(ret, 0)); break
    L.append('}')
    words_of[start] = used
    return '\n'.join(L)

text = [function(s) for s in hot]
def digest(ws):
    h = 0x9E3779B9
    for w in ws: h = ((h ^ w) * 0x85EBCA77) & 0xFFFFFFFF; h ^= h >> 15
    return h
with open(out_path, 'w') as f:
    f.write('// Written by tools/iop/translate.py\n#include "iop/fast_code.hpp"\n\nusing namespace ps2::iop::fast;\n\n')
    for s in hot: f.write('static bool f_%05X(u32 at);\n' % s)
    f.write('\n' + '\n\n'.join(text) + '\n\n')
    ranges, first = [], []
    for s in hot:
        ws = sorted(words_of[s]); first.append(len(ranges)); k = 0
        while k < len(ws):
            j = k
            while j + 1 < len(ws) and ws[j + 1] == ws[j] + 4: j += 1
            ranges.append((ws[k], j - k + 1, digest([word(x) for x in ws[k:j + 1]]))); k = j + 1
    first.append(len(ranges))
    f.write('static const Range kRanges[] = {\n' + ''.join('    {0x%05X, %d, 0x%08Xu},\n' % r for r in ranges) + '};\n')
    entries = [(a, n, k) for n, s in enumerate(hot) for k, a in enumerate(labels_of[s])]
    firsts = {}
    for a, n, k in entries:
        if a not in firsts or k == 0: firsts[a] = (n, k)
    f.write('static const Entry kEntries[] = {\n' + ''.join('    {0x%05X, %d, %d},\n' % (a, *firsts[a]) for a in sorted(firsts)) + '};\n')
    f.write('static const Function kFunctions[] = {%s};\n' % ', '.join('f_%05X' % s for s in hot))
    f.write('static const unsigned kFirst[] = {%s};\n\n' % ', '.join(map(str, first)))
    f.write('void register_iop_code() { install({kFunctions, kFirst, kRanges, kEntries, %d, %d}); }\n' % (len(hot), len(firsts)))
print('%d lines, %d entries' % (sum(t.count('\n') for t in text), len(firsts)))
