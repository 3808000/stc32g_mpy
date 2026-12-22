print(1 + 2 * 3)
print((1 + 2) * 3)
print(10 // 3, 10 % 3, -10 // 3, -10 % 3)
print(1.5 + 2.25, 3 / 2)
print(7 & 3, 7 | 8, 7 ^ 3, 1 << 4, 32 >> 2)
print(-5, +5, ~0)

print(1 < 2, 2 <= 2, 3 > 4, 1 == 1, 1 != 2)
print(True and False, True or False, not False)
print(1 < 2 and 2 < 3)

s = "Hello"
print(s + " " + "STC")
print(len(s), s[0], s[-1])
print("ell" in s, "zzz" not in s)
print(int("42"), float("2.5"), str(123), bool(0), bool("x"))

a = [1, 2, 3]
a.append(4)
print(a, len(a), a[-1])
a[0] = 10
print(a)
t = (1, "two", 3.5)
print(t, len(t), t[1])
print(list(range(3)), tuple(range(3)))

total = 0
for i in range(1, 6):
    if i == 3:
        continue
    total += i
print("total", total)

n = 0
while n < 5:
    n += 1
    if n == 4:
        break
print("n", n)

def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)
print("fib", fib(10))

g = 1
def bump():
    global g
    g += 1
    return g
print(bump(), bump(), g)

def pair(x):
    return x, x * 2
p = pair(5)
print(p, p[0], p[1])
x, y = pair(7)
print(x, y)
for ch in "ab":
    print(ch)

import sys
print(sys.platform, sys.byteorder)

from machine import Pin
p = Pin("P52", Pin.OUT)
print(type(p), p.value())
