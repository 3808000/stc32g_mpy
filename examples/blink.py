# 核心板蓝色 LED (P5.2) 闪烁
import time
from machine import Pin

led = Pin("P52", Pin.OUT)

while True:
    led.toggle()
    print("LED =", led.value())
    time.sleep_ms(200)
