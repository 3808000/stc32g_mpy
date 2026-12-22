# Run from the USB REPL with TIM9 and TIM10 free. No file or GPIO access.
import time
from machine import Timer

n9 = 0
n10 = 0

def cb9():
    global n9
    n9 += 1

def cb10():
    global n10
    n10 += 1

t9 = Timer(9, period_ms=50, callback=cb9)
try:
    t10 = Timer(10, period=100, callback=cb10)
    try:
        start = time.ticks_ms()
        for j in range(220):
            time.sleep_ms(5)
            if time.ticks_diff(time.ticks_ms(), start) >= 1020:
                break
    finally:
        t10.deinit()
finally:
    t9.deinit()

elapsed = time.ticks_diff(time.ticks_ms(), start)
counts = (n9, n10)
time.sleep_ms(220)
print('elapsed_ms TIM9 TIM10', elapsed, n9, n10)
assert counts == (n9, n10)
assert 1020 <= elapsed <= 1070
assert 19 <= n9 <= 22 and 9 <= n10 <= 11
print('TIMERS PASS')

print(1.5)
assert len(str(1.5)) == 3
assert repr(-0.125) == '-0.125'
for j in range(500):
    assert repr([1.5, -0.25, [2.0]]) == '[1.5, -0.25, [2.0]]'
print('FLOAT PASS')
