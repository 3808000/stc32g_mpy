# Extended language features regression

# dict
d = {"a": 1, "b": 2}
d["c"] = 3
print(d["a"], d["c"], len(d), "b" in d, "z" in d)
print(d.get("b"), d.get("z", 9))
print(d.pop("b"), len(d))
d.update({"d": 4})
print("d" in d, sorted(d.keys()), sorted(d.values()))
ks = []
for kv in d.items():
    ks.append(kv[0])
print(sorted(ks))
e = dict(x=1, y=2)
print(e, dict([("p", 3)]))

# slicing
s = "abcdefgh"
print(s[1:4], s[:3], s[-2:], s[::2], s[1:7:2], s[::-1], s[5:1:-1])
a = [0, 1, 2, 3, 4, 5]
print(a[1:4], a[:2], a[-2:], a[::2], a[::-1])
t = (10, 20, 30, 40)
print(t[1:3], t[::-1])

# power and sequence repetition
print(2 ** 10, 2 ** 0, 2.0 ** 3)
print("-" * 5, 3 * "ab", [1, 2] * 2, (5,) * 3)

# default arguments
def f(a, b=10, c=100):
    return a + b + c
print(f(1), f(1, 2), f(1, 2, 3))

# list methods
x = [3, 1, 2]
x.append(4)
x.insert(0, 9)
print(x, x.pop(), x.pop(0))
x.remove(2)
print(x, x.index(3), x.count(3))
x.extend([5, 6])
x.reverse()
print(x)
x.sort()
print(x)
x.clear()
print(x, len(x))

# tuple methods
u = (1, 2, 2, 3)
print(u.index(2), u.count(2))

# str methods
print("AbC".upper(), "AbC".lower())
print("  hi  ".strip(), "xxhixx".lstrip("x"), "xxhixx".rstrip("x"))
print("hello".find("l"), "hello".rfind("l"), "hello".index("o"), "hello".count("l"))
print("hello".startswith("he"), "hello".endswith("lo"))
print("hello".replace("l", "L"))
print("a,b,c".split(","), "abc".split())
print("-".join(["a", "b", "c"]))
print("123".isdigit(), "abc".isalpha(), " \t".isspace())

# dict methods
m = {"k": 1}
print(m.get("k"), m.get("q", -1), len(m.items()))
m.clear()
print(len(m))

