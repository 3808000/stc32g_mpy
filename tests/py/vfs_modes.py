# VFS text open modes and basic errors

import fs
print("mount", fs.mount())

with open("mode.txt", "w") as f:
    print("w_in", f.closed)
    f.write("one")
print("w_out", f.closed)

with open("mode.txt") as f:
    print("default", f.read() == "one")

with open("mode.txt", "w") as f:
    f.write("two")
with open("mode.txt") as f:
    print("truncate", f.read() == "two")

with open("append.txt", "a") as f:
    f.write("a")
with open("append.txt", "a") as f:
    f.write("b")
with open("append.txt") as f:
    print("append", f.read() == "ab")

with open("textmode.txt", "wt") as f:
    f.write("t")
with open("textmode.txt", "rt") as f:
    print("text_mode", f.read() == "t")

with open("xnew.txt", "x") as f:
    f.write("new")
with open("xnew.txt") as f:
    print("xnew", f.read() == "new")
try:
    open("xnew.txt", "x")
except OSError as e:
    print("x_exists", e.errno, e.args[0] == e.errno)

try:
    open("missing.txt", "r")
except OSError as e:
    print("missing", e.errno, e.args == (2,), e.args[0] == e.errno)

with open("mode.txt", "r") as f:
    try:
        f.write("no")
    except Exception:
        print("write_ro", "err")
with open("wonly.txt", "w") as f:
    try:
        f.read()
    except Exception:
        print("read_wo", "err")
try:
    open("mode.txt", "q")
except Exception:
    print("bad_mode", "err")
