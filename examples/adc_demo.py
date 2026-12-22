# P1.0 模拟输入采样
import time
from machine import ADC

adc = ADC("P10")

while True:
    print("raw:", adc.read(), "u16:", adc.read_u16())
    time.sleep_ms(200)
