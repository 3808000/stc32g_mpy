# 硬件 SPI1（SCK=P15, MOSI=P13, MISO=P14）与 I2C1（SCL=P15, SDA=P14）
# 注意两者共用 P1.5/P1.4，示例默认只演示其中一个；按需注释切换
from machine import SPI, I2C

spi = SPI(1, baudrate=1000000, mode=0)
spi.write([0x9F, 0x00, 0x00, 0x00])   # 例如读取 JEDEC ID 的命令+哑元
print("spi rx:", spi.read(3))

# i2c = I2C(1, freq=100000)
# print("i2c scan:", i2c.scan())
# i2c.writeto(0x50, "hello")
# print("i2c rx:", i2c.readfrom(0x50, 4))
