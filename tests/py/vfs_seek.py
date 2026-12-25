# VFS seek/tell regression

import fs
print("mount", fs.mount())

with open("seek.txt", "w") as f:
    f.write("0123456789")
with open("seek.txt", "r") as f:
    print("tell0", f.tell())
    x = f.read(4)
    print("tell4", x, f.tell())
    f.seek(2)
    y = f.read(2)
    print("seek2", y, f.tell())
    f.seek(-3, 2)
    z = f.read()
    print("seekend", z, f.tell())
    f.seek(0)
    f.seek(3, 1)
    w = f.read(2)
    print("seekcur", w, f.tell())
    try:
        f.seek(-1)
    except Exception:
        print("negseek", "err")
