# Filesystem slot-limit, overwrite, remount and filename limits
# (runs against both internal flash and W25Q64 backends)

import fs

print("mount", fs.mount())
print("empty", fs.list())

for i in range(16):
    fs.write("f" + str(i) + ".txt", "value-" + str(i))

names = sorted(fs.list())
print("count", len(names))
print("has", "f0.txt" in names, "f15.txt" in names)
print("read", fs.read("f0.txt"), fs.read("f15.txt"))

try:
    fs.write("f16.txt", "overflow")
except Exception as e:
    print("limit", e)
print("after_limit", len(fs.list()))

# Overwriting an existing name still works when all 16 slots are in use.
fs.write("f3.txt", "updated")
print("overwrite", fs.read("f3.txt"))

print("remount", fs.mount())
print("persist", len(fs.list()), fs.read("f3.txt"), fs.read("f15.txt"))

# Removing a file frees its slot for reuse.
fs.remove("f0.txt")
fs.write("f16.txt", "reused")
names = sorted(fs.list())
print("reuse", len(names), "f0.txt" in names, "f16.txt" in names)
print("reuse_read", fs.read("f16.txt"))

# 23-byte name is the maximum; 24 bytes are rejected.
fs.remove("f1.txt")
fs.write("a" * 23, "maxname")
print("maxname", fs.read("a" * 23))
try:
    fs.write("b" * 24, "x")
except Exception as e:
    print("longname", e)
print("final_count", len(fs.list()))
print("final_mount", fs.mount(), len(fs.list()))
