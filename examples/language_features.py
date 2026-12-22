# Language feature tour for stc32g_mpy

# dict
d = {"name": "STC32G", "flash": 246}
d["ram"] = 128
print(d["name"], d.get("flash"), len(d))
for k in d:
    print("key", k)

# slicing and sequence repetition
s = "stc32g-mpy"
print(s[0:6], s[::-1], "=" * 12)
print([1, 2, 3, 4][1:3], [0] * 4)

# power and default arguments
def scale(x, factor=10, offset=0):
    return x * factor + offset

print(2 ** 8, scale(3), scale(3, 2, 1))

# methods
xs = [3, 1, 2]
xs.append(4)
xs.sort(reverse=True)
print(xs, xs.pop(), xs.count(3))
print("  Hello  ".strip().lower(), "a,b,c".split(","))

# builtins and modules
print(sorted([3, 1, 2]), list(enumerate(["a", "b"])))
import math
print(int(math.sqrt(144)), math.floor(3.9), math.ceil(3.1))