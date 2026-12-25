# VFS slot limit, slot reuse, sync and remount persistence

import fs
print("mount", fs.mount())
import os

for i in range(16):
    with open("s" + str(i), "w") as f:
        f.write(str(i))
print("slot16", len(os.listdir("/")) == 16)
try:
    open("s16", "w")
except OSError as e:
    print("slot_limit", e.errno)
with open("s15") as f:
    print("slot_data", f.read() == "15")
os.remove("s0")
with open("s16", "w") as f:
    f.write("16")
print("slot_reuse", len(os.listdir("/")) == 16, "s16" in os.listdir("/"))
for i in range(1, 17):
    os.remove("s" + str(i))

with open("persist.txt", "w") as f:
    f.write("kept")
os.sync()
print("sync_ok", True)
print("remount", fs.mount())
with open("/persist.txt") as f:
    print("persist", f.read() == "kept", "persist.txt" in os.listdir("/"))
