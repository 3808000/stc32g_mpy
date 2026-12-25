# VFS edge cases: cwd rename, ENOTDIR, rmdir cwd, writer locks, with, refs

import fs
print("mount", fs.mount())
import os

os.mkdir("a")
os.mkdir("a/b")
os.chdir("a/b")
with open("keep.txt", "w") as f:
    f.write("k")
os.rename("/a", "/z")
print("cwd_rename", os.getcwd() == "/z/b")
with open("keep.txt") as f:
    print("cwd_rel", f.read() == "k")
with open("/z/b/keep.txt") as f:
    print("cwd_abs", f.read() == "k")
os.chdir("/")

with open("plain", "w") as f:
    f.write("p")
try:
    open("plain/x", "w")
except OSError as e:
    print("open_notdir", e.errno)
try:
    os.mkdir("plain/sub")
except OSError as e:
    print("mkdir_notdir", e.errno)
try:
    os.stat("plain/x")
except OSError as e:
    print("stat_notdir", e.errno)
try:
    os.listdir("plain/")
except OSError as e:
    print("listdir_file", e.errno)

os.mkdir("empty")
os.chdir("empty")
try:
    os.rmdir(".")
except OSError as e:
    print("rmdir_cwd", e.errno)
try:
    os.rmdir("/empty")
except OSError as e:
    print("rmdir_cwd_abs", e.errno)
print("cwd_still", os.getcwd() == "/empty")
os.chdir("/")
os.rmdir("empty")

w = open("lock.txt", "w")
w.write("one")
try:
    open("lock.txt", "w")
except OSError as e:
    print("write_busy", e.errno)
try:
    open("lock.txt", "a")
except OSError as e:
    print("append_busy", e.errno)
try:
    open("lock.txt", "r")
except OSError as e:
    print("read_while_write", e.errno)
w.close()
with open("lock.txt") as f:
    print("lock_data", f.read() == "one")

r1 = open("lock.txt")
r2 = open("lock.txt")
print("readers_ok", r1.read() == "one", r2.read() == "one")
try:
    open("lock.txt", "w")
except OSError as e:
    print("write_while_read", e.errno)
r1.close()
try:
    open("lock.txt", "w")
except OSError as e:
    print("write_while_one_reader", e.errno)
r2.close()
with open("lock.txt", "w") as f:
    f.write("two")

ran = False
try:
    with open("missing.txt"):
        ran = True
except OSError as e:
    print("with_missing", e.errno, ran)
ran2 = False
try:
    with 42:
        ran2 = True
except TypeError:
    print("with_bad", ran2)
cf = open("lock.txt")
cf.close()
ran3 = False
try:
    with cf:
        ran3 = True
except ValueError:
    print("with_closed", ran3, cf.closed)

f = open("ref.txt", "w")
f.write("a")
f2 = f
del f
try:
    open("ref.txt", "w")
except OSError as e:
    print("ref_still_busy", e.errno)
del f2
with open("ref.txt", "w") as g:
    g.write("b")
with open("ref.txt") as g:
    print("ref_reopen", g.read() == "b")

def hold():
    h = open("ref2.txt", "w")
    h.write("x")
hold()
with open("ref2.txt", "w") as h:
    h.write("y")
with open("ref2.txt") as h:
    print("local_release", h.read() == "y")
