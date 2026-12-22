# 持久文件系统示例
# 默认使用内部 Flash/EEPROM（需在 STC-ISP 设置 EEPROM 大小 16KB）；
# 若 mpy_config.h 选择 W25Q64 后端，则使用外接 W25Q64
# （CS=P6.4, SCK=P8.3, MOSI=P8.1, MISO=P8.2，SPI2_CH4）
import fs

if fs.mount():
    print("files:", fs.list())
    fs.write("hello.txt", "Hello filesystem!")
    print("read:", fs.read("hello.txt"))
    print("files:", fs.list())
    fs.remove("hello.txt")
    # 写入 main.py 后复位，固件会自动运行它
    # fs.write("main.py", "import time\r\nfrom machine import Pin\r\n...")
else:
    print("filesystem mount failed")