import time
from machine import Pin, ADC, PWM, UART

led = Pin("P52", Pin.OUT)
led.on()
print("on", led.value())
led.off()
print("off", led.value())
led.toggle()
print("toggle", led.value())

adc = ADC("P10")
print("adc", adc.read(), adc.read_u16())

pwm = PWM("P10", freq=1000, duty_u16=32768)
print("pwm duty", pwm.duty_u16())
pwm.duty_u16(65535)
print("pwm duty2", pwm.duty_u16())

uart = UART(1, baudrate=115200)
print("uart any", uart.any())
uart.write("hello")
print("ticks", time.ticks_ms())
time.sleep_ms(10)
print("ticks2", time.ticks_ms())
