# UART1: TX=P3.7, RX=P3.6, 115200 回显
from machine import UART

uart = UART(1, baudrate=115200)
print("UART1 echo ready (TX=P37, RX=P36)")

while True:
    data = uart.read(1)
    if data:
        uart.write(data)
