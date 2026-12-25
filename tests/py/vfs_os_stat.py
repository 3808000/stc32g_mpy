# VFS os.stat and os.ilistdir regression

import fs
print("mount", fs.mount())
import os

os.mkdir("dir1")
os.mkdir("dir1/sub")
with open("/dir1/sub/f.txt", "w") as f:
    f.write("nested")
with open("/top.txt", "w") as f:
    f.write("top")

st_dir = os.stat("/dir1")
print("stat_dir", len(st_dir) == 10, st_dir[0] & 0x4000 != 0,
      st_dir[0] & 0x8000 == 0,
      st_dir[7] == 0 and st_dir[8] == 0 and st_dir[9] == 0)
st_file = os.stat("/top.txt")
print("stat_file", len(st_file) == 10, st_file[0] & 0x8000 != 0,
      st_file[0] & 0x4000 == 0, st_file[6] == 3, st_file[8] == 0)

inames = []
itypes = {}
isizes = {}
ilens = []
for e in os.ilistdir("/"):
    inames.append(e[0])
    itypes[e[0]] = e[1]
    isizes[e[0]] = e[3]
    ilens.append(len(e))
print("ilist", sorted(inames) == ["dir1", "top.txt"],
      itypes["dir1"] == 0x4000, itypes["top.txt"] == 0x8000,
      ilens == [4, 4], isizes["dir1"] == 0, isizes["top.txt"] == 3)
os.chdir("/dir1")
dn = []
for e in os.ilistdir():
    dn.append(e[0])
print("ilist_cwd", dn == ["sub"])
