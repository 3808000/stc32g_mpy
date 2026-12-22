# del and for-loop / assignment unpacking regression

a = 1
del a
try:
    print(a)
except NameError:
    print("del-name")

xs = [1, 2, 3]
del xs[1]
print("del-list", xs)
del xs[-1]
print("del-list-neg", xs)

d = {"k": 1, "j": 2}
del d["k"]
print("del-dict", len(d), "j" in d)

p = 1
q = 2
del p, q
print("del-multi")

try:
    del d.nope
except AttributeError:
    print("del-attr")

def local_del():
    v = 5
    del v
    try:
        return v
    except NameError:
        return -1

print("del-local", local_del())

pairs = [(1, "a"), (2, "b")]
for k, v in pairs:
    print("pair", k, v)

d2 = {"x": 10, "y": 20}
out = []
for k, v in d2.items():
    out.append((k, v))
print("items", out)

for (i, j), k in [((1, 2), 3), ((4, 5), 6)]:
    print("nested", i, j, k)

a1, (a2, a3) = 1, (2, 3)
print("unpack", a1, a2, a3)
[b1, b2] = [4, 5]
print("listtarget", b1, b2)