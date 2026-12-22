# Extended builtins and modules regression

# builtins
print(abs(-7), abs(-2.5), min(3, 1, 2), max([4, 9, 2]))
print(sum([1, 2, 3]), any([0, 1]), all([1, 2]), all([1, 0]))
print(round(2.6), round(2.4), chr(65), ord("A"))
print(hex(255), bin(5), oct(9))
print(sorted([3, 1, 2]), sorted([3, 1, 2], reverse=True))
print(list(reversed([1, 2, 3])))
print(list(enumerate(["a", "b"])))
print(list(zip([1, 2], [3, 4])))
print(list("abc"), tuple([1, 2]))

# modules
import math
import gc
import os
print(int(math.sqrt(81)), math.floor(2.7), math.ceil(2.1), math.trunc(-2.9))
print(int(math.fabs(-3.5)), math.pi > 3.14, math.e > 2.71)
print(gc.mem_free() >= 0, gc.mem_alloc() >= 0)
print(os.sep, os.getcwd(), os.uname()[0])

# reverse sorting
q = [3, 1, 2]
q.sort(reverse=True)
print(q, sorted(q, reverse=True))

# int() base, eval, exec
print(int("ff", 16), int("101", 2), int("0x1f", 0), int("  -42  "))
print(eval("6 * 7"), eval("[1, 2][1]"))
exec("evx = 11")
print(evx)

# extended math
print(round(math.sin(math.pi / 2)), round(math.cos(math.pi)), round(math.tan(0.0)))
print(round(math.exp(0.0)), round(math.log(1.0)), round(math.log10(1000.0)))
print(round(math.pow(2.0, 10.0)), round(math.fmod(7.0, 3.0)))
print(round(math.degrees(math.radians(180.0))), math.isfinite(1.0), math.isnan(0.0))
