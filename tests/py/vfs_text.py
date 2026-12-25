# VFS text spanning several sectors and line iteration

import fs
print("mount", fs.mount())

with open("big.txt", "w") as f:
    for i in range(200):
        f.write("line-" + str(i) + "-" + ("x" * (i % 37)) + "\n")
count = 0
first = ""
last = ""
with open("big.txt", "r") as f:
    for line in f:
        if count == 0:
            first = line
        last = line
        count += 1
print("text_iter", count, first == "line-0-\n", last == "line-199-" + ("x" * 14) + "\n")
with open("big.txt", "r") as f:
    lines = f.readlines()
print("text_lines", len(lines), lines[37] == "line-37-\n")

# The first UTF-8 codepoint straddles the reader's 64-byte scan boundary.
with open('chars', 'w+', encoding='utf-8') as f:
    assert f.write('a' * 63 + '中🙂é\n尾') == 68
    f.seek(0)
    assert f.read(64) == 'a' * 63 + '中'
    assert f.tell() == 66
    assert f.readline(1) == '🙂'
    assert f.readline() == 'é\n'
    assert f.read(1) == '尾' and f.read() == ''
with open('chars', 'wb') as f:
    f.write(b'\xe4\xb8')
with open('chars') as f:
    try:
        f.read(1)
        assert False
    except ValueError:
        assert f.tell() == 0
