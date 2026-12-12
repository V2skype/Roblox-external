import re
import sys

def strings(path, minlen=5, encoding='ascii'):
    data = open(path, 'rb').read()
    if encoding == 'utf16':
        pat = rb'(?:[\x20-\x7e]\x00){%d,}' % minlen
    else:
        pat = rb'[\x20-\x7e]{%d,}' % minlen
    out = []
    for m in re.finditer(pat, data):
        s = m.group()
        out.append((m.start(), s.decode('utf-16-le' if encoding == 'utf16' else 'ascii', 'replace')))
    return out

if __name__ == '__main__':
    path = sys.argv[1]
    minlen = int(sys.argv[2]) if len(sys.argv) > 2 else 5
    enc = sys.argv[3] if len(sys.argv) > 3 else 'ascii'
    for off, s in strings(path, minlen, enc):
        print(f'{off:08x}  {s}')
