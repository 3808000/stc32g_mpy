# Temporary ASTs must not consume the whole arena or overwrite escaped code.
import math
import time
import utime
from machine import SPI, I2C, Timer

exec('def saved(n):\n    return n * 2')
funcs = [saved]
del saved
for i in range(1000):
    assert eval('1 + 2') == 3
    exec('x = 40')
print('nested', funcs[0](21), x)
for i in range(250):
    try:
        eval('1 +')
    except SyntaxError:
        pass
print('recovery', funcs[0](22))

print('identity', len is len, utime.ticks_ms is time.ticks_ms)
print('buffer', len('z' * 30000), ('ab' * 3)[::-1])
print('replace', 'abc'.replace('', '-'), 'abc'.replace('', 'X', 2), ''.replace('', '!'))
print('join', '-'.join(['one', '', 'two']), 'hello'.upper())
a = [1, 2]
try:
    a[len(a)] = 3
except IndexError:
    print('bounds', a)
a.extend(a)
print('copy', a, sorted(a, reverse=True), reversed(a))
try:
    math.fmod(5, 0)
except ValueError:
    print('domain')
s = SPI(1)
b = I2C(1)
t = Timer(10, period_ms=100)
print(type(s), repr(s), type(b), repr(b), type(t), repr(t))
t.deinit()

# Slow callbacks must not enter another Python callback on their own stack.
events = []
def slow():
    events.append(9)
    t9.deinit()
    time.sleep_ms(15)
    events.append(90)
def other():
    events.append(10)
    t10.deinit()
t9 = Timer(9, period=10, callback=slow)
t10 = Timer(10, period_ms=20, callback=other)
time.sleep_ms(11)
time.sleep_ms(30)
print('timers', events)
assert events == [9, 90, 10]
