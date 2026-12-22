# TIM9 100ms 周期回调示例（回调在主上下文语句边界执行）
import time
from machine import Pin, Timer

count = 0
led = Pin("P52", Pin.OUT)

def tick():
    global count
    count += 1
    led.toggle()

tm = Timer(9, period=100, callback=tick)

for i in range(20):
    time.sleep_ms(50)
    print("count =", count)

tm.deinit()
