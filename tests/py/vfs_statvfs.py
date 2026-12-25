# VFS os.statvfs accounting regression

import fs
print("mount", fs.mount())
import os

v0 = os.statvfs("/")
print("statvfs0", len(v0) == 10, v0[0] > 0, v0[1] > 0, v0[2] > 0,
      v0[3] <= v0[2], v0[4] <= v0[2], v0[5] == 16, v0[6] == 16, v0[9] == 23)
with open("size.txt", "w") as f:
    f.write("abc")
v1 = os.statvfs("/")
print("statvfs_use", v1[6] == v0[6] - 1, v1[3] < v0[3])
os.remove("size.txt")
v2 = os.statvfs("/")
print("statvfs_free", v2[6] == v0[6], v2[3] == v0[3])
