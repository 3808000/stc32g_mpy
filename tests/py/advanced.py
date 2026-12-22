import time
from machine import Pin, SPI, I2C, Timer
import fs

# SPI1 fixed pins P15/P13/P14 (host simulates no device -> reads 0xFF)
spi = SPI(1, baudrate=1000000)
print("spi", spi.write("abc"))
print("spiread", spi.read(3))

# SPI2 fixed pins P83/P81/P82
spi2 = SPI(2, baudrate=1000000)
print("spi2", spi2.write("de"))
print("spi2read", spi2.read(2))

# I2C1 fixed pins P15/P14 (host returns no devices)
i2c = I2C(1, freq=100000)
print("i2c", i2c.scan())

# Timer TIM9 callback runs from main context at statement boundaries
cnt = 0
def cb():
    global cnt
    cnt += 1
tm = Timer(9, period=10, callback=cb)
time.sleep_ms(25)
print("tm1", cnt)
time.sleep_ms(15)
print("tm2", cnt)
tm.deinit()
time.sleep_ms(30)
print("tm3", cnt)

# W25Q64 flat filesystem (host HAL emulates the flash)
print("mount", fs.mount())
print("list0", fs.list())
fs.write("hello.txt", "Hello W25Q64!")
print("size", len(fs.read("hello.txt")))
print("read", fs.read("hello.txt"))
fs.write("b.txt", "BBB")
print("list1", len(fs.list()))
print("remount", fs.mount())
print("persist", fs.read("hello.txt"), fs.read("b.txt"))
fs.remove("b.txt")
print("exists_b", "b.txt" in fs.list())
