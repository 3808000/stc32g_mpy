# VFS rename regression (file, conflict, cross-directory, directory)

import fs
print("mount", fs.mount())
import os

with open("old.txt", "w") as f:
    f.write("old")
os.rename("old.txt", "new.txt")
print("rename_list", sorted(os.listdir("/")) == ["new.txt"])
with open("new.txt") as f:
    print("rename_data", f.read() == "old")
try:
    open("old.txt")
except OSError as e:
    print("old_gone", e.errno)

with open("other.txt", "w") as f:
    f.write("other")
try:
    os.rename("new.txt", "other.txt")
except OSError as e:
    print("rename_conflict", e.errno)
with open("new.txt") as f:
    a = f.read()
with open("other.txt") as f:
    b = f.read()
print("rename_keep", a == "old", b == "other")
try:
    os.rename("nope", "x")
except OSError as e:
    print("rename_missing", e.errno)

os.mkdir("dir2")
os.rename("new.txt", "/dir2/moved.txt")
print("move_dir", os.listdir("/dir2") == ["moved.txt"])
with open("/dir2/moved.txt") as f:
    print("move_data", f.read() == "old")

os.mkdir("rd")
os.mkdir("rd/sub")
with open("rd/sub/x.txt", "w") as f:
    f.write("rx")
os.rename("rd", "rd2")
print("dir_rename", "rd" not in os.listdir("/"),
      "rd2" in os.listdir("/"), os.listdir("/rd2") == ["sub"])
with open("/rd2/sub/x.txt") as f:
    print("dir_rename_data", f.read() == "rx")
