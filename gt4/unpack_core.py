#!/usr/bin/env python3
"""unpack_core.py CORE.GT4|GAME.iso OUT.elf: the game's main program out of your own copy, as an ELF file.

CORE.GT4: 2 bytes, the unpacked size (4 bytes), then a deflate stream. In it two names with their lengths before them, how many
pieces there are, where the program begins, and every piece with its address and size. (How it is laid out is known from
gt4-staticrecomp by moesuito, scripts/ee_producer.py, MIT.)"""
import struct, sys, zlib

def from_iso(f, name=b'CORE.GT4;1'):
    def sectors(n, size): f.seek(n * 2048); return f.read(size)
    p = sectors(16, 2048)
    if p[1:6] != b'CD001': sys.exit('that is no disc image')
    d = sectors(*struct.unpack_from('<I', p, 158), struct.unpack_from('<I', p, 166)[0]); o = 0
    while o < len(d):
        n = d[o]
        if not n: o = (o // 2048 + 1) * 2048; continue
        if d[o + 33:o + 33 + d[o + 32]] == name: return sectors(struct.unpack_from('<I', d, o + 2)[0], struct.unpack_from('<I', d, o + 10)[0])
        o += n
    sys.exit('there is no CORE.GT4 on it')

def main(source, out):
    with open(source, 'rb') as f: core = f.read() if source.upper().endswith('.GT4') else from_iso(f)
    size, = struct.unpack_from('<I', core, 2)
    p = zlib.decompressobj(-15).decompress(core[6:])
    if len(p) != size: sys.exit('unpacked %d bytes, but it should be %d' % (len(p), size))
    o = 0
    for _ in range(2): o += 2 + struct.unpack_from('<H', p, o)[0]
    count, entry = struct.unpack_from('<iI', p, o); o += 8; parts = []
    for _ in range(count):
        at, n = struct.unpack_from('<II', p, o); parts.append((at, p[o + 8:o + 8 + n])); o += 8 + n
    parts = sorted(x for x in parts if len(x[1]) > 64)
    first = parts[0][0]; out_bytes = bytearray(4096 + parts[-1][0] - first + len(parts[-1][1]))
    struct.pack_into('<16sHHIIIIIHHHHHH', out_bytes, 0, b'\x7fELF\x01\x01\x01', 2, 8, 1, entry, 52, 0, 0x20924001, 52, 32, len(parts), 40, 0, 0)
    for k, (at, b) in enumerate(parts):
        where = 4096 + at - first
        struct.pack_into('<8I', out_bytes, 52 + 32 * k, 1, where, at, at, len(b), len(b), 7, 128); out_bytes[where:where + len(b)] = b
    open(out, 'wb').write(out_bytes)
    print('%s: begins at %08X, %s' % (out, entry, ', '.join('%d bytes at %08X' % (len(b), at) for at, b in parts)))

if __name__ == '__main__':
    if len(sys.argv) != 3: sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
