# VFS directories, cwd and path normalization regression

import fs
print("mount", fs.mount())
import os

print("cwd0", os.getcwd() == "/")
print("sep", os.sep == "/")

os.mkdir("dir1")
print("list_root", sorted(os.listdir("/")) == ["dir1"])
print("list_default", sorted(os.listdir()) == ["dir1"])
print("list_dot", sorted(os.listdir(".")) == ["dir1"])
print("list_dir1", os.listdir("dir1") == [])
os.chdir("dir1")
print("cwd1", os.getcwd() == "/dir1")
os.mkdir("sub")
print("list_sub", os.listdir() == ["sub"])
os.chdir("sub")
print("cwd2", os.getcwd() == "/dir1/sub")
with open("f.txt", "w") as f:
    f.write("nested")
with open("f.txt") as f:
    print("rel_read", f.read() == "nested")
os.chdir("../..")
print("cwd3", os.getcwd() == "/")
os.chdir("./dir1/./sub")
print("cwd4", os.getcwd() == "/dir1/sub")
os.chdir("/")
print("cwd5", os.getcwd() == "/")
with open("/dir1/sub/f.txt") as f:
    print("abs_read", f.read() == "nested")
with open("/dir1/./sub/../sub/f.txt") as f:
    print("norm_read", f.read() == "nested")
with open("/dir1/../top.txt", "w") as f:
    f.write("top")
