# VFS closed state, flush and with auto-close on exception/return

import fs
print("mount", fs.mount())

f = open("closed.txt", "w")
print("closed0", f.closed)
f.write("x")
print("flush", f.flush())
f.close()
print("closed1", f.closed)
f.close()
print("closed2", f.closed)
try:
    f.read()
except Exception:
    print("closed_read", "err")
with open("closed.txt") as f:
    print("closed_data", f.read() == "x")

with open("ctxok.txt", "w") as f:
    saved0 = f
    f.write("ok")
print("ctx_ok", saved0.closed)

saved = None
try:
    with open("ctx.txt", "w") as f:
        saved = f
        f.write("ctx")
        raise ValueError("ctxboom")
except ValueError as e:
    print("ctx_exc", e, saved.closed)
with open("ctx.txt") as f:
    print("ctx_data", f.read() == "ctx")

def early():
    with open("early.txt", "w") as f:
        f.write("early")
        return f
h = early()
print("ret_close", h.closed)
with open("early.txt") as f:
    print("ret_data", f.read() == "early")

saved2 = None
def boom():
    global saved2
    with open("boom.txt", "w") as f:
        saved2 = f
        f.write("boom")
        raise ValueError("inner")
try:
    boom()
except ValueError as e:
    print("fn_exc", e, saved2.closed)
with open("boom.txt") as f:
    print("fn_data", f.read() == "boom")
