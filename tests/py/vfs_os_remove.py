# VFS remove/unlink/rmdir regression

import fs
print("mount", fs.mount())
import os

os.mkdir("dir2")
with open("dir2/moved.txt", "w") as f:
    f.write("old")
os.remove("/dir2/moved.txt")
print("remove_list", os.listdir("/dir2") == [])
os.rmdir("/dir2")
print("rmdir_ok", "dir2" not in os.listdir("/"))
try:
    os.remove("gone.txt")
except OSError as e:
    print("remove_missing", e.errno)

os.mkdir("tree")
os.mkdir("tree/sub")
with open("tree/sub/x.txt", "w") as f:
    f.write("x")
os.remove("tree/sub/x.txt")
os.rmdir("tree/sub")
os.rmdir("tree")
print("rmdir_tree", "tree" not in os.listdir("/"))

with open("unlink.txt", "w") as f:
    f.write("u")
os.unlink("unlink.txt")
print("unlinked", "unlink.txt" not in os.listdir("/"))
