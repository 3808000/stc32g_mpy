# VFS binary open modes regression

import fs
print("mount", fs.mount())

with open("bin.dat", "wb") as f:
    f.write(b"ab\x00cd")
with open("bin.dat", "rb") as f:
    print("wr_bin", f.read() == b"ab\x00cd")
with open("bin.dat", "ab") as f:
    f.write(b"ef")
with open("bin.dat", "r+b") as f:
    f.seek(1)
    f.write(b"Z")
    f.seek(0)
    print("rplus_b", f.read() == b"aZ\x00cdef")
with open("bin.dat", "w+b") as f:
    f.write(b"\x00\x01")
    f.seek(0)
    print("wplus_b", f.read() == b"\x00\x01")
with open("bin.dat", "a+b") as f:
    f.write(b"\x02")
    f.seek(0)
    print("aplus_b", f.read() == b"\x00\x01\x02")
with open("xplus.bin", "x+b") as f:
    f.write(b"q")
    f.seek(0)
    print("xplus_b", f.read() == b"q")
try:
    open("xplus.bin", "xb")
except OSError as e:
    print("x_bin_exists", e.errno)
