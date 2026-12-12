import os

paths = [
    r"C:\Users\janos\Downloads\newv3uimatrixwithpatch_1786513862\newuiv3.exe",
    r"C:\Users\janos\Downloads\dadad\loader\loader.exe",
    r"C:\Users\janos\Downloads\dadad\loader\app.exe",
    r"C:\Users\janos\Downloads\dadad\loader\map.exe",
    r"C:\Users\janos\Downloads\newv3uimatrixwithpatch_1786513862\version.dat",
]

rc4 = bytes(range(256))
aes = bytes.fromhex("637c777bf26b6fc53001672bfed7ab76")
tail = bytes(range(200, 256))

for p in paths:
    d = open(p, "rb").read()
    name = os.path.basename(p)
    print("%-12s len %8d | rc4sbox %#x | rc4tail %#x | aes_sbox %#x | 00-0f x4 %#x" % (
        name, len(d),
        d.find(rc4) if d.find(rc4) >= 0 else -1,
        d.find(tail) if d.find(tail) >= 0 else -1,
        d.find(aes) if d.find(aes) >= 0 else -1,
        d.find(bytes(range(16)) * 4) if d.find(bytes(range(16)) * 4) >= 0 else -1,
    ))
