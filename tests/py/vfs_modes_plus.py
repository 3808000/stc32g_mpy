# VFS update mode (+) regression

import fs
print("mount", fs.mount())

with open("mode.txt", "w") as f:
    f.write("two")

with open("mode.txt", "r+") as f:
    first = f.read()
    f.seek(0)
    f.write("T")
print("rplus", first == "two")
with open("mode.txt") as f:
    print("rplus_read", f.read() == "Two")

with open("mode.txt", "w+") as f:
    f.write("abc")
    f.seek(0)
    print("wplus", f.read() == "abc")

with open("mode.txt", "a+") as f:
    f.write("d")
    f.seek(0)
    print("aplus", f.read() == "abcd")

with open("xplus.txt", "x+") as f:
    f.write("xp")
    f.seek(0)
    print("xplus", f.read() == "xp")
try:
    open("xplus.txt", "x+")
except OSError as e:
    print("xplus_exists", e.errno)
