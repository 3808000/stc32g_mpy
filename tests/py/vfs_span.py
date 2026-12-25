# VFS chunked multi-sector reads/writes and append regression

import fs
print("mount", fs.mount())

vals = []
for i in range(256):
    vals.append(i)
unit = bytes(vals)
data = unit * 20

sizes = [1, 17, 255, 256, 257, 511, 512, 513, 1000, 33, 777]
pos = 0
k = 0
with open("span.bin", "wb") as f:
    while pos < len(data):
        n = sizes[k % len(sizes)]
        k += 1
        end = pos + n
        if end > len(data):
            end = len(data)
        f.write(data[pos:end])
        pos = end
print("chunked_write", pos == 5120, k > len(sizes))

def csum(buf):
    s = 0
    for i in range(len(buf)):
        s = (s * 31 + buf[i]) % 65521
    return s

csizes = [3, 137, 512, 1, 1025, 7, 600]
idx = 0
total = 0
rsum = 0
ok = True
with open("span.bin", "rb") as f:
    while True:
        n = csizes[idx % len(csizes)]
        idx += 1
        part = f.read(n)
        if len(part) == 0:
            break
        if part != data[total:total + len(part)]:
            ok = False
        for j in range(len(part)):
            rsum = (rsum * 31 + part[j]) % 65521
        total += len(part)
print("chunked_read", total == 5120, ok, rsum == csum(data))

with open("span.bin", "r+b") as f:
    f.seek(512)
    mid = f.read(3)
    f.seek(0, 2)
    print("bin_seek", mid == data[512:515], f.tell() == 5120)

with open("span2.bin", "wb") as f:
    f.write(unit[:100])
with open("span2.bin", "ab") as f:
    for i in range(10):
        f.write(unit)
with open("span2.bin", "rb") as f:
    got = f.read()
print("append_span", len(got) == 2660, got[:100] == unit[:100], got[100:356] == unit)
