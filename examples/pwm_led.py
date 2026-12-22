# P1.0 输出 PWM（PWMA_CH1P_P10），占空比来回变化
import time
from machine import PWM

pwm = PWM("P10", freq=1000, duty_u16=0)
duty = 0

while True:
    pwm.duty_u16(duty)
    print("duty_u16 =", duty)
    duty = (duty + 4096) & 0xFFFF
    time.sleep_ms(80)
