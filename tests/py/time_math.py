# time.ticks_add and math.fmod regression

import time
import math

# ticks_add: normal, negative, and 32-bit wrap
print("add", time.ticks_add(100, 20), time.ticks_add(100, -30))
print("add0", time.ticks_add(0, 0))
print("addmax", time.ticks_add(2147483647, 1))
print("addmin", time.ticks_add(time.ticks_add(-2147483647, -1), -1))
print("addwrap", time.ticks_add(2147483647, 2147483647))
print("addneg", time.ticks_add(-100, 50))
print("diff", time.ticks_diff(5, -1), time.ticks_diff(time.ticks_add(-2147483647, -1), 2147483647))
print("adddiff", time.ticks_diff(time.ticks_add(1000, 123), 1000))
print("adddiff2", time.ticks_diff(time.ticks_add(2147483640, 20), 2147483640))

# math.fmod: regular cases and sign handling
print("fmod", math.fmod(7.0, 3.0), math.fmod(-7.0, 3.0))
print("fmodneg", math.fmod(7.0, -3.0), math.fmod(-7.0, -3.0))
print("fmodfrac", math.fmod(5.5, 2.0), math.fmod(1.25, 0.5))
print("fmodsmall", math.fmod(2.0, 3.0), math.fmod(10.0, 5.0))
print("fmodzero", math.fmod(0.0, 3.0))

# large dividends (including negative divisors)
print("fmodbig", math.fmod(1e10, 3.0), math.fmod(-1e10, 3.0))
print("fmodbig2", math.fmod(1e10, -3.0), math.fmod(-1e10, -3.0))
print("fmodbig3", math.fmod(1e10, 6.0))

# tiny divisors: bounded, sign-preserving, and exact 2^-30 scaling
r = math.fmod(1.0, 1e-10)
print("fmodtiny", r >= 0.0 and r < 1e-10)
r = math.fmod(-1.0, 1e-10)
print("fmodtinyn", r <= 0.0 and r > -1e-10)
r = math.fmod(1.0, -1e-10)
print("fmodtinyd", r >= 0.0 and r < 1e-10)
r = math.fmod(1e10, 1e-10)
print("fmodbigtiny", r >= 0.0 and r < 1e-10)
r = math.fmod(1e30, 7.0)
print("fmodhuge", r >= 0.0 and r < 7.0)
r = math.fmod(10.0, 3.0 / 1073741824)
print("fmodtinyexact", round(r * 1073741824))

# The initial Newton estimate must work far from 1 in either direction.
print('roots', math.sqrt(1e30) / 1e15, math.sqrt(1e-30) * 1e15)
print('format', 1.5, len(str(1.5)), repr(-0.125), [0.0, 1.00002, 1.999999])
print('nested', repr([1, [-1.5, 2.25], 3.0, 4]))
for pad in range(495, 514):
    text = repr(['x' * pad, -1.25, 123])
    assert text == ("['" + 'x' * pad + "', -1.25, 123]")[:512]
print('scientific', 1e10, -1e-10, float(' 1.5E+2 '), float('25e-2'))
print('class', math.isfinite(math.exp(90)), math.isnan(1e50 - 1e50), math.isfinite(1e50))
for text in ['1e', '1e+', 'e2', '1e201', '2\x00x']:
    try:
        float(text)
        print('unexpected conversion')
    except ValueError:
        pass