# VFS filename and path length boundaries

import fs
print("mount", fs.mount())
import os

n23 = "a" * 23
with open(n23, "w") as f:
    f.write("max")
with open(n23) as f:
    print("name23", f.read() == "max")
try:
    open("b" * 24, "w")
except OSError as e:
    print("name24", e.errno)

d22 = "d" * 22
os.mkdir(d22)
st_d22 = os.stat("/" + d22)
print("dir22", st_d22[0] & 0x4000 != 0, os.listdir("/" + d22) == [])
try:
    os.mkdir("e" * 23)
except OSError as e:
    print("dir23", e.errno)
try:
    os.mkdir("aaaaaaaaaaaa/bbbbbbbbbbb")
except OSError as e:
    print("path24", e.errno)
os.rmdir("/" + d22)
