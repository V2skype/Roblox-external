import sys

MASK = (1 << 64) - 1
GOLD = 0x9E3779B97F4A7C15
M1 = 0xBF58476D1CE4E5B9
M2 = 0x94D049BB133111EB


def step(v):
    v = (v + GOLD) & MASK
    t = v
    t = ((t ^ (t >> 30)) * M1) & MASK
    t = ((t ^ (t >> 27)) * M2) & MASK
    return v, ((t >> 55) ^ (t >> 24)) & 0xFF


def main():
    path, out = sys.argv[1], sys.argv[2]
    maxlen = int(sys.argv[3]) if len(sys.argv) > 3 else 200
    data = open(path, 'rb').read()
    n = len(data)
    seen = set()
    results = []
    for off in range(0, n - 8 - maxlen, 8):
        seed = int.from_bytes(data[off:off + 8], 'little')
        v = seed
        plain = bytearray(maxlen)
        ok = 0
        v, k = step(v)
        b0 = data[off + 8] ^ k
        if not (0x20 <= b0 <= 0x7E):
            continue
        plain[0] = b0
        ok = 1
        for i in range(1, maxlen):
            v, k = step(v)
            b = data[off + 8 + i] ^ k
            plain[i] = b
            if 0x20 <= b <= 0x7E:
                ok += 1
            elif b == 0 and ok >= 4:
                s = plain[:ok].decode('ascii')
                if s not in seen:
                    seen.add(s)
                    results.append('%08x  %s' % (off, s))
                break
            else:
                break
    with open(out, 'w', encoding='utf-8') as f:
        f.write('\n'.join(results) + '\n')
    print('found', len(results))


main()
