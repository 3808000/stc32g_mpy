# VFS bytes, UTF-8 encode/decode and embedded NUL regression

import fs
print("mount", fs.mount())

s = "中文é"
enc = s.encode()
print("encode", enc == b"\xe4\xb8\xad\xe6\x96\x87\xc3\xa9", len(enc) == 8)
print("decode", enc.decode() == s)
print("encode_explicit", "AZ".encode("utf-8") == b"AZ")
print("decode_explicit", b"AZ".decode("utf-8") == "AZ")
bs = bytes([0, 1, 65, 255])
print("bytes", len(bs), bs[0], bs[2], bs[3], bs[0:2] == b"\x00\x01", bs[1:3] == b"\x01A", bs + b"z" == b"\x00\x01A\xffz")
print("brepr", repr(b"\x00\xff") == "b'\\x00\\xff'")

with open("utf8.txt", "w") as f:
    f.write(s)
with open("utf8.txt") as f:
    txt = f.read()
print("utf8_text", txt == s, len(txt.encode()) == 8)
with open("utf8.bin", "wb") as f:
    f.write(enc)
with open("utf8.bin", "rb") as f:
    raw = f.read()
print("utf8_bin", raw == enc, raw.decode() == s)

with open("nul.bin", "wb") as f:
    f.write(b"a\x00b\x00c")
with open("nul.bin", "rb") as f:
    nraw = f.read()
print("nul_bin", len(nraw) == 5, nraw[1] == 0, nraw == b"a\x00b\x00c")
with open("nul.txt", "w") as f:
    f.write("a\x00b")
with open("nul.txt") as f:
    ntxt = f.read()
print("nul_text", len(ntxt) == 3, ntxt == "a\x00b", ntxt[1] == chr(0))
