# Filesystem backend regression (works for both internal flash and W25Q64)

import fs

print("mount", fs.mount())
print("empty", fs.list())

big = "0123456789" * 200
fs.write("big.txt", big)
got = fs.read("big.txt")
print("big", len(got), got[0:10], got[-3:])

# overwrite with a shorter file (frees the old sectors)
fs.write("big.txt", "short")
print("short", fs.read("big.txt"))

fs.write("zero.txt", "")
print("zero", len(fs.read("zero.txt")))

fs.write("second.txt", "hello")
print("files", sorted(fs.list()))
print("second", fs.read("second.txt"))

fs.remove("big.txt")
print("removed", sorted(fs.list()))

# multi-sector allocation again after removal
fs.write("again.txt", "x" * 1600)
again = fs.read("again.txt")
print("again", len(again), again[0], again[-1])

print("remount", fs.mount())
print("persist", fs.read("again.txt")[-1], fs.read("zero.txt") == "")
fs.remove("zero.txt")
print("final", sorted(fs.list()))