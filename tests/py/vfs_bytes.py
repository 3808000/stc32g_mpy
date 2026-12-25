# VFS empty files, 0..255 range, sector boundaries and overwrite regression

import fs
print("mount", fs.mount())

with open("empty.txt", "w") as f:
    pass
with open("empty.txt") as f:
    print("empty_text", len(f.read()) == 0)
with open("empty.bin", "wb") as f:
    f.write(b"")
with open("empty.bin", "rb") as f:
    print("empty_bin", len(f.read()) == 0)

vals = []
for i in range(256):
    vals.append(i)
unit = bytes(vals)
assert 255 in unit and b'\x00\x01' in unit and b'\xff\x00' not in unit
print("unit", len(unit), unit[0], unit[127], unit[255], unit[1:4] == b"\x01\x02\x03")
data = unit * 20
print("pattern", len(data), data[0] == 0, data[256] == 0, data[511] == 255)

bounds = []
for n in [511, 512, 513, 1024, 1025, 4096]:
    with open("bound.bin", "wb") as f:
        f.write(data[:n])
    with open("bound.bin", "rb") as f:
        got = f.read()
    bounds.append(len(got) == n and got == data[:n])
print("boundaries", bounds)

with open("ov.txt", "w") as f:
    f.write("abcdef")
with open("ov.txt", "w") as f:
    f.write("xy")
with open("ov.txt") as f:
    print("trunc_short", f.read() == "xy")
with open("ov.txt", "a") as f:
    f.write("z")
with open("ov.txt", "r+") as f:
    f.seek(1)
    f.write("Q")
with open("ov.txt") as f:
    print("update", f.read() == "xQz")

with open("nulspan.bin", "wb") as f:
    f.write(b"head\x00mid\x00tail")
with open("nulspan.bin", "rb") as f:
    got = f.read()
print("nul_span", len(got) == 13, got == b"head\x00mid\x00tail", got[4] == 0, got[8] == 0)
