# VFS readline/readlines/iteration regression

import fs
print("mount", fs.mount())

with open("lines.txt", "w") as f:
    f.write("alpha\nbeta\n\ngamma")
with open("lines.txt", "r") as f:
    a = f.readline()
    b = f.readline()
    rest = f.readlines()
    print("readline", repr(a), repr(b), len(rest), repr(rest[0]), repr(rest[1]))
with open("lines.txt", "r") as f:
    lines = []
    for line in f:
        lines.append(line)
    print("iter", len(lines), repr(lines[0]), repr(lines[2]), repr(lines[3]))
with open("lines.txt", "r") as f:
    print("readn", repr(f.read(5)), repr(f.read(0)), repr(f.read(3)))
with open("lines.txt", "r") as f:
    all_data = f.read()
    eof = f.read()
    eof_line = f.readline()
    eof_lines = f.readlines()
    print("eof", repr(all_data), repr(eof), repr(eof_line), len(eof_lines))

with open("blines.bin", "wb") as f:
    f.write(b"one\ntwo\n\x00three")
with open("blines.bin", "rb") as f:
    l1 = f.readline()
    l2 = f.readline()
    l3 = f.read()
    print("bin_lines", l1 == b"one\n", l2 == b"two\n", l3 == b"\x00three")
with open("blines.bin", "rb") as f:
    n = 0
    first = b""
    for line in f:
        if n == 0:
            first = line
        n += 1
    print("bin_iter", n, first == b"one\n")
