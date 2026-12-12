import sys, math, collections

SIGS = [
    (b'PK\x03\x04', 'zip local header'),
    (b'PK\x05\x06', 'zip EOCD'),
    (b'MZ', 'MZ'),
    (b'7z\xbc\xaf\x27\x1c', '7z'),
    (b'Rar!\x1a\x07', 'rar'),
    (b'\x1f\x8b\x08', 'gzip'),
    (b'BZh', 'bzip2'),
    (b'\xfd7zXZ', 'xz'),
    (b'\x28\xb5\x2f\xfd', 'zstd'),
    (b'\x04\x22\x4d\x18', 'lz4'),
    (b'\x00\x01\x02\x03\x04\x05\x06\x07', 'opcode table start'),
    (b'\x1bLua', 'luau/lua bytecode'),
    (b'RSDS', 'pdb'),
    (b'\x89PNG', 'png'),
]

def ent(b):
    if not b: return 0.0
    c = collections.Counter(b)
    n = len(b)
    return -sum((v/n)*math.log2(v/n) for v in c.values())

path = sys.argv[1]
data = open(path, 'rb').read()
print('size %d (0x%x)' % (len(data), len(data)))
print('overall entropy %.2f' % ent(data))
# per 1 MiB blocks
print('block entropy:')
for off in range(0, len(data), 1 << 22):
    print('  %08x  %.2f' % (off, ent(data[off:off + (1 << 22)])))
for sig, name in SIGS:
    hits = []
    start = 0
    while len(hits) < 12:
        i = data.find(sig, start)
        if i < 0: break
        hits.append(i)
        start = i + 1
    if hits:
        print('%-18s %s' % (name, ' '.join('0x%x' % h for h in hits)))
