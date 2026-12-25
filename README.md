# STC32G144K246 MicroPython

面向 **STC32G144K246** 的轻量级 MicroPython 兼容固件，提供 USB CDC REPL、raw REPL、常用 Python 语法、硬件外设接口和标准 Python 风格的文件操作。

- 支持内部 Flash 和外接 W25Qxx 文件系统
- 支持 `mpremote` 文件传输
- 提供 `vscode-extension/`，用于在 VS Code 中管理设备文件
- 文件与目录最多共享 16 个槽位
- 内部 Flash 单文件最大 15,872 字节，W25Qxx 单文件最大 65,535 字节
- 路径最长 23 字节，文本文件使用 UTF-8
- 内部 Flash 固件使用 16 KB EEPROM，W25Qxx 和无文件系统固件使用 2 KB EEPROM

这是 MicroPython 兼容子集，不是完整的 CPython 或官方 MicroPython。暂不支持 `mpremote mount`，完整 Python 对象模型也未实现。当前 VFS 版本已通过主机模拟、Keil 构建和协议测试，实体板验证仍待完成。
