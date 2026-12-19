import re, struct, sys

DEST = {'x': 8, 'y': 4, 'z': 2, 'w': 1}
BC = {'x': 0, 'y': 1, 'z': 2, 'w': 3}
NOP_U, NOP_L = 0x000002FF, 0x8000033C

U_BC = dict(ADD=0x00, SUB=0x04, MADD=0x08, MSUB=0x0C, MAX=0x10, MINI=0x14, MUL=0x18)
U_VV = dict(ADD=0x28, MADD=0x29, MUL=0x2A, MAX=0x2B, SUB=0x2C, MSUB=0x2D, OPMSUB=0x2E, MINI=0x2F)
U_Q = dict(MULq=0x1C, ADDq=0x20, MADDq=0x21, SUBq=0x24, MSUBq=0x25)
U_I = dict(MAXi=0x1D, MULi=0x1E, MINIi=0x1F, ADDi=0x22, MADDi=0x23, SUBi=0x26, MSUBi=0x27)
A_BC = dict(ADDA=0x00, SUBA=0x04, MADDA=0x08, MSUBA=0x0C, MULA=0x18)
A_VV = dict(ADDA=0x28, MADDA=0x29, MULA=0x2A, SUBA=0x2C, MSUBA=0x2D, OPMULA=0x2E)
A_I = dict(MULAi=0x1E, ADDAi=0x22, MADDAi=0x23)
A_Q = dict(MULAq=0x1C, ADDAq=0x20, MADDAq=0x21)
CONV = dict(ITOF0=0x10, ITOF4=0x11, ITOF12=0x12, ITOF15=0x13, FTOI0=0x14, FTOI4=0x15, FTOI12=0x16, FTOI15=0x17, ABS=0x1D)

def dest(s): return sum(DEST[c] for c in s)
def special(i): return ((i >> 2) << 6) | 0x3C | (i & 3)
def vf(t):
    m = re.fullmatch(r'vf(\d+)([xyzw]?)', t)
    if not m or int(m[1]) > 31: raise ValueError('bad vf ' + t)
    return int(m[1]), m[2]
def vi(t):
    m = re.fullmatch(r'vi(\d+)', t)
    if not m or int(m[1]) > 15: raise ValueError('bad vi ' + t)
    return int(m[1])

def enc_u(d, ft, fs, fd, f): return d << 21 | ft << 16 | fs << 11 | fd << 6 | f

def upper(t):
    flags = 0
    t = t.strip()
    if t.endswith('[E]'): flags, t = 0x40000000, t[:-3].strip()
    if not t or t == 'NOP': return NOP_U | flags
    op, _, rest = t.partition(' ')
    a = [x.strip() for x in rest.split(',')]
    name, _, ds = op.partition('.')
    d = dest(ds) if ds else 0
    if name == 'CLIPw':
        fs, ft = vf(a[0])[0], vf(a[1])[0]
        return 14 << 21 | ft << 16 | fs << 11 | special(0x1F) | flags
    if name in CONV: return d << 21 | vf(a[0])[0] << 16 | vf(a[1])[0] << 11 | special(CONV[name]) | flags
    if name in U_Q: return enc_u(d, 0, vf(a[1])[0], vf(a[0])[0], U_Q[name]) | flags
    if name in U_I: return enc_u(d, 0, vf(a[1])[0], vf(a[0])[0], U_I[name]) | flags
    if name in A_I: return d << 21 | vf(a[1])[0] << 11 | special(A_I[name]) | flags
    if name in A_Q: return d << 21 | vf(a[1])[0] << 11 | special(A_Q[name]) | flags
    b = name[-1] if name[-1] in 'xyzw' else ''
    base = name[:-1] if b else name
    if a[0] == 'ACC':
        fs, ft = vf(a[1])[0], vf(a[2])[0]
        i = A_BC[base] + BC[b] if b else A_VV[base]
        return d << 21 | ft << 16 | fs << 11 | special(i) | flags
    fd, fs, ft = vf(a[0])[0], vf(a[1])[0], vf(a[2])[0]
    return enc_u(d, ft, fs, fd, U_BC[base] + BC[b] if b else U_VV[base]) | flags

def lspecial(i): return 0x80000000 | (i >> 2) << 6 | 0x3C | (i & 3)
MEMI = re.compile(r'(-?\w+)?\((vi\d+)(\+\+)?\)')

def lower(t, pc, labels):
    t = t.strip()
    if not t or t == 'NOP': return NOP_L
    op, _, rest = t.partition(' ')
    a = [x.strip() for x in rest.split(',')] if rest else []
    name, _, ds = op.partition('.')
    d = dest(ds) if ds else 0
    num = lambda s: int(s, 0)
    if name in ('LQ', 'SQ', 'ILW', 'ISW', 'LQI', 'SQI'):
        m = MEMI.fullmatch(a[1]); off = num(m[1] or '0') & 0x7FF; base = vi(m[2])
        if name == 'LQI': return lspecial(0x34) | d << 21 | vf(a[0])[0] << 16 | base << 11
        if name == 'SQI': return lspecial(0x35) | d << 21 | base << 16 | vf(a[0])[0] << 11
        if name == 'LQ': return 0x00 << 25 | d << 21 | vf(a[0])[0] << 16 | base << 11 | off
        if name == 'SQ': return 0x01 << 25 | d << 21 | base << 16 | vf(a[0])[0] << 11 | off
        if name == 'ILW': return 0x04 << 25 | d << 21 | vi(a[0]) << 16 | base << 11 | off
        return 0x05 << 25 | d << 21 | vi(a[0]) << 16 | base << 11 | off
    if name in ('IADDIU', 'ISUBIU'):
        v = num(a[2]); assert 0 <= v < 32768
        return (0x08 if name == 'IADDIU' else 0x09) << 25 | (v >> 11) << 21 | vi(a[0]) << 16 | vi(a[1]) << 11 | (v & 0x7FF)
    if name in ('IADD', 'ISUB', 'IAND', 'IOR'):
        return 0x80000000 | vi(a[2]) << 16 | vi(a[1]) << 11 | vi(a[0]) << 6 | dict(IADD=0x30, ISUB=0x31, IAND=0x34, IOR=0x35)[name]
    if name == 'DIV':
        fs, fc = vf(a[1]); ft, tc = vf(a[2])
        return lspecial(0x38) | BC[tc] << 23 | BC[fc] << 21 | ft << 16 | fs << 11
    if name == 'WAITQ': return lspecial(0x3B)
    if name == 'MOVE': return lspecial(0x30) | d << 21 | vf(a[0])[0] << 16 | vf(a[1])[0] << 11
    if name == 'MR32': return lspecial(0x31) | d << 21 | vf(a[0])[0] << 16 | vf(a[1])[0] << 11
    if name == 'MFIR': return lspecial(0x3D) | d << 21 | vf(a[0])[0] << 16 | vi(a[1]) << 11
    if name == 'MTIR':
        fs, fc = vf(a[1]); return lspecial(0x3C) | BC[fc] << 21 | vi(a[0]) << 16 | fs << 11
    if name == 'XTOP': return lspecial(0x68) | vi(a[0]) << 16
    if name == 'XGKICK': return lspecial(0x6C) | vi(a[0]) << 11
    if name == 'FCAND': return 0x12 << 25 | num(a[1])
    if name == 'FCSET': return 0x11 << 25 | num(a[0])
    if name == 'FMAND': return 0x1A << 25 | vi(a[0]) << 16 | vi(a[1]) << 11
    rel = lambda l: ((labels[l] - (pc + 8)) // 8) & 0x7FF
    if name == 'B': return 0x20 << 25 | rel(a[0])
    if name in ('IBNE', 'IBEQ'): return (0x29 if name == 'IBNE' else 0x28) << 25 | vi(a[1]) << 16 | vi(a[0]) << 11 | rel(a[2])
    if name in ('IBLTZ', 'IBGTZ', 'IBLEZ', 'IBGEZ'):
        return dict(IBLTZ=0x2C, IBGTZ=0x2D, IBLEZ=0x2E, IBGEZ=0x2F)[name] << 25 | vi(a[0]) << 11 | rel(a[1])
    raise ValueError('unknown lower: ' + t)

def assemble(text):
    lines, labels, pc = [], {}, 0
    for raw in text.splitlines():
        s = raw.split(';')[0].strip()
        if not s: continue
        if s.endswith(':'): labels[s[:-1]] = pc; continue
        u, _, l = s.partition('|')
        lines.append((pc, u, l, raw)); pc += 8
    out = bytearray()
    for pc, u, l, raw in lines:
        try:
            imm = re.match(r'\s*LOI\s+(\S+)', l)
            if imm:
                out += struct.pack('<fI', float(imm[1]), upper(u) | 0x80000000)
            else: out += struct.pack('<II', lower(l, pc, labels), upper(u))
        except Exception as e: raise SystemExit(f'vuasm: {raw.strip()}: {e!r}')
    return bytes(out), labels

if __name__ == '__main__':
    code, labels = assemble(open(sys.argv[1]).read())
    with open(sys.argv[2], 'w') as f:
        f.write('/* generated by tools/vuasm.py */\n')
        for k, v in labels.items(): f.write(f'#define VU_{k} {v // 8}\n')
        w = struct.unpack('<%dI' % (len(code) // 4), code)
        f.write(f'#define VU_PAIRS {len(code) // 8}\nstatic const unsigned int vu_code[{len(w)}] __attribute__((aligned(16))) = {{\n')
        for i in range(0, len(w), 8): f.write('    ' + ', '.join('0x%08X' % x for x in w[i:i + 8]) + ',\n')
        f.write('};\n')
    print(f'{len(code) // 8} instruction pairs, labels {labels}')
