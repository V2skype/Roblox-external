import sys

MASK = (1 << 64) - 1
GOLD = 0x9E3779B97F4A7C15
M1 = 0xBF58476D1CE4E5B9
M2 = 0x94D049BB133111EB


def keystream(seed, count):
    out = []
    v = seed
    for _ in range(count):
        v = (v + GOLD) & MASK
        t = v
        t = ((t ^ (t >> 30)) * M1) & MASK
        t = ((t ^ (t >> 27)) * M2) & MASK
        out.append(((t >> 55) ^ (t >> 24)) & 0xFF)
    return out


def try_decrypt(data, off, maxlen=96):
    if off + 8 + maxlen > len(data):
        return None
    seed = int.from_bytes(data[off:off + 8], 'little')
    ks = keystream(seed, maxlen)
    plain = bytes(data[off + 8 + i] ^ ks[i] for i in range(maxlen))
    # a valid blob is printable then a NUL terminator
    n = 0
    while n < len(plain) and 0x20 <= plain[n] <= 0x7E:
        n += 1
    if n >= 4 and n < len(plain) and plain[n] == 0:
        return plain[:n].decode('ascii')
    return None


path = sys.argv[1]
data = open(path, 'rb').read()
seen = set()
for off in range(0, len(data) - 24, 8):
    s = try_decrypt(data, off)
    if s and s not in seen:
        seen.add(s)
        print('%08x  %s' % (off, s))
