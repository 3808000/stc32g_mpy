# STC32G144K246 MicroPython 兼容固件（stc32g_mpy）

面向 **STC32G144K246（Ai8052U，80251 内核，246 KiB Flash / 16 KiB edata + 128 KiB XRAM）**
的轻量级 MicroPython 风格脚本固件。固件通过原生 USB-CDC（核心板 Type-C）提供交互式
REPL，兼容 MicroPython raw REPL 协议，可用 `mpremote` 在 PC 上直接运行脚本。

> **说明**：上游 MicroPython 没有 80251 后端，SDCC MCS-251 也无法直接编译完整
> MicroPython 源码。本工程是一个干净实现的 **MicroPython 兼容子集**（AST 解释器 +
> 引用计数对象系统），目标是在 246 KiB Flash 内提供尽量实用的交互/脚本开发体验。

---

## 1. 功能概览

- **控制台**：USB-CDC 虚拟串口（`/dev/ttyACM0`）
- **REPL**：
  - 友好 REPL：`>>> ` / `... `，表达式求值回显，多行块，退格，`Ctrl-C`、`Ctrl-D` 软复位
  - **MicroPython raw REPL**：`Ctrl-A` 进入 / `Ctrl-B` 退出，兼容 `mpremote run/exec/eval/repl`
  - **raw-paste 模式**：支持 `Ctrl-E 'A' Ctrl-A` 探测（`R\x01`）、128 字节窗口流控分块、
    `Ctrl-D` 结束与标准输出/异常帧，长脚本可高速粘贴执行（`mpremote run` 自动使用）
  - 可用 `mpremote run` 直接运行 PC 上的脚本；内部 Flash 中的 `main.py` 可上电自运行
    （默认内部 Flash 文件系统，无需外接 W25Qxx 芯片）
- **语言**：`int`（32 位）、`float`（32 位单精度）、`bool`、`None`、`str`、`list`、`tuple`、
  `dict`、`range`、用户函数（递归、`global`、默认参数）、`if/elif/else`、`while`、`for`、
  `break/continue`、`try/except/else/finally`、`raise`、`assert`、`del`、元组/列表解包、
  `and/or/not`、常用算术/比较/位运算（含 `**`）、序列 `*` 重复、
  切片 `a[start:stop:step]`、`in`、`is`、属性、下标、函数调用（含关键字参数）、
  `import` / `from ... import`
- **内建函数**：`print`（`sep`/`end`）、`len`、`range`、`int`（支持 `int(s, base)`，`base=0`
  自动识别 `0x/0b/0o`）、`float`、`str`、`repr`、`bool`、`type`、`abs`、`list`、`tuple`、
  `dict`、`min`、`max`、`sum`、`any`、`all`、`round`（可选 ndigits）、`chr`、`ord`、`hex`、`bin`、
  `oct`、`sorted`（`reverse=`）、`reversed`、`enumerate`、`zip`、`eval`、`exec`、`bytes`、`open`（启用 VFS 时）
- **方法**：`list`（`append/pop/clear/insert/remove/index/count/reverse/extend/sort`；
  `extend` 支持自扩展 `a.extend(a)`）、`tuple`（`index/count`）、`str`（`upper/lower/
  strip/lstrip/rstrip`（可选 chars）、`find/rfind/index`（可选 start/end）、`count`、
  `startswith/endswith`（可选 start/end）、`replace`（可选 count）、`split`（可选 sep/maxsplit）、
  `join`、`isdigit/isalpha/isspace`）、`dict`（`get/keys/values/items/pop/clear/update`）
- **模块**：
  - `machine`：`Pin`、`ADC`、`PWM`、`UART`（1..8，可选 tx/rx 引脚）、`SPI`（1/2）、`I2C`（1）、
    `Timer`（9/10）、`reset()`
  - `time`（别名 `utime`）：`sleep`、`sleep_ms`、`sleep_us`、`ticks_ms`、`ticks_us`、
    `ticks_add`、`ticks_diff`、`time`
  - `sys`：`platform`、`version`、`implementation`、`byteorder`
  - `fs`：持久文件系统，编译期可选 **内部 Flash/EEPROM**（默认，无需外围芯片）或外接
    **W25Qxx（最低 W25Q16）**；支持 `main.py` 上电自启动；16 个文件与目录共享槽位、存储名 ≤23 字节、
    删除释放槽位、非空白未知介质拒绝挂载且不会误格式化
  - `math`：`pi`、`e`、`sqrt`、`fabs`、`floor`、`ceil`、`trunc`、`pow`、`fmod`、`sin`、`cos`、
    `tan`、`exp`、`log`、`log10`、`radians`、`degrees`、`isfinite`、`isnan`（内置单精度实现，不依赖 libm；
    `fmod` 支持大被除数/极小除数，除数为 0 抛 `ValueError`）
  - `gc`：`collect`、`mem_free`、`mem_alloc`、`enable`、`disable`、`threshold`
  - `os` 支持目录、文件状态、空间查询和改名。`with open(...)` 可分块读取 UTF-8 文本与 `bytes`，接口见第 7.6 节
- **编译期配置**：`src/mpy_config.h` 一个头文件选择文件系统后端（内部 Flash / W25Qxx / 关闭）、
  内部 Flash 预留大小，以及 `math/gc/os/eval/exec/raw-paste` 等可选功能的裁剪开关
- **硬件外设**：GPIO、ADC、PWM、UART1..8、硬件 SPI1/SPI2、硬件 I2C1、定时器中断回调（TIM9/TIM10）
- **内存与回收**：48 KiB 对象堆 + 48 KiB AST arena；16 位饱和引用计数；临时 `eval/exec`
  解析的 AST 在返回后回退，创建函数会固定（pin）当前 AST 水位直到软复位
- **下载模式**：通过串口发送 `@STCISP#` 触发软复位进入 STC ISP 下载模式

---

## 2. 目录结构

```
stc32g_mpy/
├── Makefile                  # 固件 / 主机 / 测试构建入口
├── README.md
├── src/                      # 可移植解释器核心
│   ├── mpy.h / mpy_config.h / mp_ast.h / mp_hal.h
│   │                                    # 公共接口、编译期配置、AST、HAL 接口
│   ├── mp_lexer.c/.h / mp_parser.c      # 词法 + 递归下降语法分析
│   ├── mp_obj.c / mp_mem.c / mp_error.c # 对象系统、堆/arena、错误状态
│   ├── mp_eval.c                        # AST 求值器与执行引擎（含切片/dict/默认参数）
│   ├── mp_builtins.c                    # 内建函数、对象方法、模块导入
│   ├── mp_machine.c                     # machine 外设类（Pin/ADC/PWM/UART/SPI/I2C/Timer）
│   ├── mp_extra_modules.c               # time / sys / math / gc / os 模块
│   ├── mp_fs.c                          # 文件系统：内部 Flash 或 W25Qxx（按配置选择）
│   ├── mp_vfs.c / mp_vfs_path.c         # 文件对象、逻辑目录和 os 文件接口
│   └── mp_repl.c                        # 友好 REPL / raw REPL（mpremote 兼容）
├── firmware/                 # STC32G144K246 目标端口
│   ├── main.c                           # 固件入口（含 fs main.py 自启动）
│   ├── hal_stc32.c                      # USB-CDC、tick、GPIO/ADC/PWM/UART/SPI/I2C/IAP
│   ├── hal_timer.c                      # TIM9/TIM10 初始化
│   ├── isr.c/.h                         # 最小中断向量（USB、TIM0、TIM9/10）
│   ├── zf_compat.c                      # 最小中断开关实现
│   ├── override/                        # zf_assert 空实现头（避免拉入 debug/fifo/printf）
│   ├── keil_compat/                     # Keil C251 兼容补充（stdint.h、START251.A51）
│   └── pwm_table.inc                    # 原厂 PWM 头生成的引脚→通道表
├── host/                     # PC 模拟 HAL、主机 REPL/运行器（内部 Flash 与 W25Q 两套主机二进制）
├── tests/                    # 主机回归、raw REPL 协议、HAL/REPL/boot 单测、双后端文件系统测试
├── examples/                 # 示例脚本
├── tools/
│   ├── gen_pwm_table.py                 # 重新生成 PWM 引脚表
│   ├── keil/build.py                    # Keil C251 命令行构建（私有工具副本 + 单字节中断号补丁）
│   └── stc251/build.py                  # STC IDE 自带 C251 编译器的无头构建（实验性）
└── third_party/seekfree_repo/           # 逐飞 STC32G144K 开源库（Keil 构建依赖）
```

Keil C251 构建使用仓库内 `third_party/seekfree_repo/Seekfree_STC32G144K_100Pin_Opensource_Library/libraries`
的逐飞库；SDCC 构建依赖同级目录 `../Seekfree_STC32G144K_100Pin_Opensource_Library`
（可用 `LIBROOT=...` 覆盖）。

---

## 3. 快速开始

### 3.1 主机模拟（无需硬件）

```bash
cd /home/teze/STC/stc32g_mpy
make host
./host/mpy_host examples/hello.py
./host/mpy_host                 # 主机交互 REPL
make test                       # 全部主机测试：HAL/REPL/boot 单测 + 内部/W25Q 双后端脚本回归
make -C host test_hal           # HAL 模拟自测（77 checks）
```

主机模拟器与固件共用同一套 `src/` 核心代码，`host/hal_host.c` 模拟 GPIO/ADC/PWM/UART/
SPI/I2C/Timer、内部 Flash EEPROM 以及 8 MiB W25Q64 行为模型（用于分别验证两种文件系统后端）。
`make host` 默认生成内部 Flash 后端的 `host/mpy_host`；`make test` 还会构建
`host/mpy_host_w25`（W25Q 后端），并默认对两套主机二进制分别运行脚本回归（可用
`MPY_HOST=...` 指定单个主机二进制）。主机 `mpy_host file.py` 单文件源码上限 64 KiB。

### 3.2 编译 STC32G144K246 固件

完整功能集（dict、切片、`**`、str/list/dict 方法、math/gc/os、异常等）推荐使用
**Keil C251** 构建，代码密度显著高于 SDCC，Windows 下已直接验证：

```bash
python tools/keil/build.py          # 或 make keil
# -> build-keil/out/firmware.hex / .bin / .map / .omf
```

`tools/keil/build.py` 默认查找 `D:\KEIL5\KEIL251`（可用环境变量 `KEIL_ROOT` 覆盖）。
它会把 `C251/BIN/INC/LIB/ASM` 复制到 `build-keil/keil-tool/`，只对**私有副本**的
`C251.EXE` 打一字节扩展中断号补丁（文件偏移 `0xD1D01`，`0x1F -> 0xFF`，用于 TIM9/TIM10
中断号 98；仅适用于 C251 V5.60.0.0），并生成私有 `TOOLS.INI` 让现有 Keil 授权继续生效；
安装目录本身不被修改。脚本用多线程并行编译 `src/*.c`、`firmware/*.c` 与逐飞库源码
（位于 `third_party/seekfree_repo/...`），编译使用 C251 最高优化等级
`OPTIMIZE(9,SIZE)`（默认 `--optimize size`；`--optimize speed` 保留作基线对比）并开启
`OBJECTADVANCED`（L251 链接期公共块子程序压缩 / Linker Code Packing）；链接时启用
`NOOVERLAY`，避免可重入/递归函数的局部变量被覆盖。链接后由 OH251 输出对应范围的
Intel HEX，并校验映像范围、Flash 预算与 `FF:0000` 复位向量。

常用参数：

| 参数 | 说明 |
|---|---|
| `--optimize speed\|size` | C251 优化目标；**默认 `size`**，`speed` 可用于对比旧基线 |
| `--fs internal\|w25qxx\|none` | 临时覆盖 `src/mpy_config.h` 的 `MP_FS_BACKEND`（不改头文件）；`w25qxx`/`none` 变体在 `build-keil/out-w25qxx/`、`build-keil/out-none/` 编译，并复制为 `build-keil/out/firmware_w25qxx.*` / `firmware_none.*`，不覆盖默认 `firmware.*` |
| `--fs-probe` | 独立生成内部 EEPROM 只读诊断版 `build-keil/probe/firmware.hex`，跳过 `main.py` 和自动建目录。不能与 `--clean` 或其他后端组合。详见第 7.6 节 |
| `--jobs N` | 并行编译线程数（默认 CPU 核数） |
| `--clean` | 先删除 `build-keil/` 再完整重建 |
| `-v` / `--verbose` | 输出每个源文件的编译结果 |

`build.py` 会读取 `src/mpy_config.h` 的配置：默认 `MP_FS_BACKEND=MP_FS_INTERNAL` 会预留
`FC:2800..FC:67FF`（16 KiB）给内部 Flash 文件系统，代码/常量基址自动移到 `FC:6800`；
外接 W25Qxx 与无文件系统版均保留 STC-ISP 要求的最小 2 KiB（`FC:2800..FC:2FFF`），代码从 `FC:3000` 开始。
内部版按 `MP_INTERNAL_FLASH_SECTORS` 计算文件区，链接预留至少为 2 KiB。构建日志会显示对应的 STC-ISP 设置。

当前 Keil C251 默认构建结果（`--optimize size`，`SIZE + NOOVERLAY`，全部语言特性、外设模块）：

| 项目 | 内部 Flash 文件系统（默认） | 外接 W25Qxx |
|---|---|---|
| 代码 + 常量（默认 `size`） | `117,149 + 12,551 = 129,700` 字节 | `115,912 + 12,416 = 128,328` 字节 |
| 可用程序空间余量 | 105,820 字节 | 121,528 字节 |
| XDATA | 26,593 字节 | 26,606 字节 |
| 128 KiB XRAM 扣除 XDATA 和 HDATA 后的余量 | 6,175 字节 | 6,162 字节 |
| 用户 EEPROM 预留 | `FC:2800 .. FC:67FF`，16 KiB（32 × 512 字节扇区） | `FC:2800 .. FC:2FFF`，2 KiB（代码基址 `FC:3000`） |
| EDATA | 15,872 / 16,384 字节（含约 15.5 KiB 硬件栈） | 15,872 / 16,384 字节 |
| HDATA（XRAM） | 98,304 字节（48 KiB 对象堆 + 48 KiB AST arena） | 98,304 字节 |
| 完整 Program Size / 映像范围 | 以本次构建输出与 `build-keil/out/firmware.map` 为准 | `build-keil/out/firmware_w25qxx.map` |

`--fs-probe` 生成内部只读诊断版，代码和常量合计 125,704 字节。
`--fs none` 关闭文件系统与 `main.py` 启动，代码和常量合计 109,019 字节，输出到
`build-keil/out-none/` 并复制为 `build-keil/out/firmware_none.*`。外接版和无文件系统版均会使用内部版的文件区地址，切换前请先备份脚本。

`build.py` 校验 HEX 校验和、Flash 地址范围、内部预留区和大小预算，并将复位、Timer0、USB、
TIM9/TIM10 四个向量的跳转目标与链接表逐项比对。四个版本的 HEX 有效数据量均与 `code+const` 一致。
BIN 在代码段和向量之间用 `0xFF` 填充，长度表示地址跨度。`--optimize speed` 只切换当前源码的编译目标，仍使用 `NOOVERLAY`。

> **SDCC 路径（历史）**：`make firmware` 仍保留 SDCC MCS-251 构建，依赖同级目录
> `../Seekfree_STC32G144K_100Pin_Opensource_Library` 与 `MCS251_BIN`
> （`~/.local/sdcc-mcs251/bin`），使用双代码段扩展 Flash 布局。Makefile 也会根据
> `src/mpy_config.h` 自动计算 `MCS251_CSEG_BASE`。旧版固件曾只剩约 0.5 KiB 余量；
> 恢复完整特性后 SDCC 版本大概率超出 246 KiB，新功能开发请以 Keil C251 构建为准。
>
> - 默认内部 Flash 方案要求芯片 **EEPROM 大小 = 16 KB**（与 32 扇区预留一致，见第 4 节）。
> - W25Qxx 和无文件系统版的代码基址为 `FC:3000`，芯片 EEPROM 设为 **2 KB**。外接芯片至少为 **W25Q16**。

### 3.3 编译期配置 `src/mpy_config.h`

所有构建（Keil / SDCC / host）共用同一个配置头文件：

```c
/* 文件系统后端：MP_FS_NONE / MP_FS_W25Q64 / MP_FS_INTERNAL */
#define MP_FS_BACKEND MP_FS_INTERNAL

/* 内部 Flash EEPROM 预留，单位 512 字节扇区；32 = 16 KiB */
#define MP_INTERNAL_FLASH_SECTORS 32

/* 可选功能裁剪：1 编译，0 移除 */
#define MP_ENABLE_MATH        1   /* import math */
#define MP_ENABLE_GC          1   /* import gc */
#define MP_ENABLE_OS          1   /* import os */
#define MP_ENABLE_VFS (MP_FS_BACKEND != MP_FS_NONE) /* open and os file operations */
#define MP_ENABLE_EVAL_EXEC   1   /* eval()/exec() */
#define MP_ENABLE_REPL_PASTE  1   /* raw-paste REPL 模式 */
```

修改后重新构建固件即可；若修改 `MP_FS_BACKEND` 或 `MP_INTERNAL_FLASH_SECTORS`，
`tools/keil/build.py` 和 `Makefile` 会自动调整链接代码基址与 HEX 输出范围。
也可以在主机测试时用 `-DMP_FS_BACKEND=1` 等命令行宏覆盖（头文件使用 `#ifndef` 保护）。
`MP_FS_W25Q64` 是编译期宏名，实际支持 Winbond W25Qxx 系列从 **W25Q16** 起的容量。
`tools/keil/build.py` 的 `--optimize` 默认 `size`，可用 `--optimize speed` 生成旧优化基线。

---

## 4. 烧录与硬件选项

```bash
cd /home/teze/STC/stcprog
# Keil 构建产物在 build-keil/out/firmware.hex（SDCC 为 build-mpy/firmware.hex）
./target/release/stcprog info  /home/teze/STC/stc32g_mpy/build-keil/out/firmware.hex
./target/release/stcprog flash /home/teze/STC/stc32g_mpy/build-keil/out/firmware.hex --usb-hid
# 或 UART（先运行命令，再给目标断电重新上电）：
./target/release/stcprog flash /home/teze/STC/stc32g_mpy/build-keil/out/firmware.hex --port /dev/ttyUSB0
```

Linux 下 USB-HID 需 udev 规则（见 `stcprog/README.md`）。

### 烧录前必须确认的芯片硬件选项

1. **CPU 模式**：32 位 / Source (251 Native)
2. **EEPROM 大小**：
   - `firmware.hex` 为默认内部 Flash 版，设为 **16 KB**。代码从 `FC:6800` 开始。
   - `firmware_w25qxx.hex` 和 `firmware_none.hex` 均设为 **2 KB**。代码从 `FC:3000` 开始。请使用已按 2 KB 预留重新链接的新版 HEX。
   - 先选好用户 EEPROM 大小，再重新打开对应的程序文件。若 STC-ISP 提示程序数据已移入 EEPROM 缓冲区，请停止下载并核对分区，清除误移入的电脑端缓冲数据后重新加载正确的 HEX。要保留板上文件时，关闭下载时一并擦除用户 EEPROM 的选项。
   - 修改 EEPROM 大小等硬件选项后需**断电重新上电一次**才生效（STC32G 手册要求）。
3. 若之前用 STC-ISP/AiCube-ISP 改过选项，请先用官方工具确认；`stcprog` 默认不发送硬件
   选项命令，会保留芯片现有设置；切换文件系统后端后请用官方工具同步 EEPROM 选项。

> **未在真实硬件上验证**：当前环境没有 STC32G144K246 实体板，编译、链接、映像布局校验
> 和主机模拟测试均已通过，但尚未上板实测。首次上电请按第 9 节清单逐项确认。

---

## 5. 连接与开发流程

烧录后核心板 Type-C 枚举为 `34bf:ff02 STC USB Serial`（`/dev/ttyACM0`）。若主机在
板子启动后才打开串口，可能错过横幅，按回车即可看到 `>>> `。

```bash
mpremote connect /dev/ttyACM0 repl
mpremote connect /dev/ttyACM0 run examples/hello.py
mpremote connect /dev/ttyACM0 run examples/blink.py
mpremote connect /dev/ttyACM0 exec "print(1 + 2)"
mpremote connect /dev/ttyACM0 eval "3 * 4"
```

`mpremote run` 通过 raw REPL 把 PC 上的脚本源码直接送入 RAM 执行，无需写入 Flash，适合
开发调试。单次源码上限 8191 字节，支持 raw-paste 分块。启用 VFS 后可用 `mpremote` 管理板上文件。
下面的命令使用 Windows 串口名，请按实际设备替换 `COM8`。先确认 `demo.py` 未被占用，上传会覆盖同名文件。

```bash
mpremote connect COM8 fs ls :/
mpremote connect COM8 fs cp examples/hello.py :/demo.py
mpremote connect COM8 fs cp :/demo.py demo-backup.py
mpremote connect COM8 exec "import os; os.rename('/demo.py', '/demo2.py')"
mpremote connect COM8 fs rm :/demo2.py
```

已用 `mpremote 1.29.0` 的传输及文件命令代码连接主机模拟器验证。`mpremote mount` 映射电脑目录及从文件动态导入模块均未实现。编辑器直接使用 raw REPL 的调用示例见第 7.6 节。

### 友好 REPL 快捷键

| 按键 | 作用 |
|---|---|
| `Enter` | 执行当前行；行尾为 `:` 进入多行块，空行结束并执行 |
| `Ctrl-C` | 取消当前行/多行块；运行中触发 `KeyboardInterrupt` |
| `Ctrl-D` | 空行时软复位（清变量与堆，停止定时器） |
| `Ctrl-A` | 进入 raw REPL（`raw REPL; CTRL-B to exit`） |
| `Ctrl-B` | 退出 raw REPL 回到友好 REPL |

### 进入下载模式

- 在友好模式向 USB-CDC 发送 `@STCISP#`（raw 模式先按 `Ctrl-B` 退出，传输期间不触发 ISP），主循环检测到后执行复位序列进入 ISP 下载模式
  （若脚本阻塞在纯 C 长操作中，可能需要按 P32+复位）。
- 也可按住 **P32** 再按 **RST**（或断电重上电）进入 USB-HID 下载。

---

## 6. 语言子集

### 6.1 支持

- 字面量：十进制/`0x`/`0b`/`0o` 整数、浮点、单/双引号字符串（`\n \r \t \\ \' \" \0 \xHH`）、
  `True/False/None`、列表 `[...]`、元组 `(...)`/`a, b`、字典 `{key: value, ...}`
- 变量与作用域：模块全局、函数局部、`global`、递归、函数默认参数
- 语句：赋值（`=`、`+= -= *= /= //= %= &= |= ^= <<= >>=`）、下标赋值、链式赋值、
  元组/列表解包（含嵌套）、`if/elif/else`、`while`、`for ... in ...`（目标可为
  `a, b` / `(a, b)` / 下标）、`break`、`continue`、`pass`、`def`、`return`、
  `try/except/else/finally`、`raise`、`assert`、`del`、`import`、`from ... import`
- 表达式：`+ - * / // % **`、序列 `*` 重复、位运算 `& | ^ ~ << >>`、比较、`and/or/not`、
  `in/not in`、`is/is not`、三元 `a if cond else b`、调用（位置/关键字参数）、属性、
  下标与切片 `a[start:stop:step]`（支持负索引/负步长）、字典字面量/下标
- 内建：`print(sep=, end=)`、`len`、`range`、`int`（支持 `int(s, base)`、`base=0` 自动进制）、
  `float`、`str`、`repr`、`bool`、`type`、`abs`、`list`、`tuple`、`dict`、`min`、`max`、`sum`、`any`、
  `all`、`round`（可选 ndigits）、`chr`、`ord`、`hex`、`bin`、`oct`、`sorted(reverse=)`、`reversed`、
  `enumerate`、`zip`、`eval`、`exec`、`bytes`、`open`（启用 VFS 时）
- 支持 `b"..."`、`bytes` 索引、切片、拼接、重复、迭代、成员测试，以及 `str.encode()`、`bytes.decode()`、`bytes.hex()`。支持单个文件对象的 `with open(...) as f`。
- 方法：
  - `list`：`append`、`pop`、`clear`、`insert`、`remove`、`index`、`count`、`reverse`、
    `extend`（自扩展安全）、`sort(reverse=)`
  - `tuple`：`index`、`count`
  - `str`：`upper`、`lower`、`strip/lstrip/rstrip`（可选 chars）、`find`、`rfind`、`index`
    （可选 start/end）、`count`、`startswith`、`endswith`（可选 start/end）、
    `replace(old, new[, count])`、`split([sep[, maxsplit]])`、`join`、`isdigit`、`isalpha`、`isspace`
  - `dict`：`get`、`keys`、`values`、`items`、`pop`、`clear`、`update`
- 异常：`try/except/else/finally`、`except Name:` / `except (A, B) as e:`、裸 `except:`、
  `raise`（可重抛）、`raise ValueError("msg")`、`assert cond[, msg]`；异常类名
  `Exception/ValueError/TypeError/NameError/ZeroDivisionError/IndexError/KeyError/
  AssertionError/RuntimeError/AttributeError/SyntaxError/ImportError/MemoryError/
  OverflowError/KeyboardInterrupt/OSError/IOError` 作为全局可调用名；现有运行时错误会按类型分类
- 模块：`math`（`pi/e/sqrt/fabs/floor/ceil/trunc/pow/fmod/sin/cos/tan/exp/log/log10/
  radians/degrees/isfinite/isnan`；`fmod(x, 0)` 抛 `ValueError`）、`gc`（`collect/mem_free/mem_alloc/enable/disable/
  threshold`）、`os`（`sep/uname` 和第 7.6 节的文件接口）、`time`（`ticks_add` 等，`utime` 别名）

### 6.2 不支持

- `bytearray`、`set`、`complex`
- 类、lambda、推导式、生成器、通用上下文管理器
- `*args`/`**kwargs`、闭包（函数只能读全局或 `global`，不能捕获外层函数局部变量）
- 链式比较的 Python 语义（`a < b < c` 左结合）
- 非整数浮点指数的 `**`（如 `2 ** 0.5` 抛错；指数须为整数或等价整数值的浮点。
  `math.pow` 支持非负底数的小数指数，负底数仅支持整数指数，否则抛 `ValueError`）
- 切片删除（`del a[1:3]`）；`del obj.attr` 会抛 `AttributeError`
- 异常值以字符串表示，`as e` 绑定在 handler 结束后仍保留；异常类名是可调用字符串而非
  真实类对象
- `machine.I2C/SPI` 的软件模式、多引脚组切换与高级特性（见第 7 节）
- CAN、USB Host、编码器、摄像头、SPI DMA、I2C 中断/从机等

---

## 7. 硬件模块 API

### 7.1 通用说明

引脚号使用字符串 `"P52"` / `"P5.2"` / `"PA3"` / `"PB7"` / `"P10.4"`，或整数编码
`port*8+bit`（0..95，P5.2 = 42）。核心板蓝色 LED 在 **P5.2**。

### 7.2 GPIO / ADC / PWM / UART

```python
import time
from machine import Pin, ADC, PWM, UART

led = Pin("P52", Pin.OUT)          # 默认 OUT；可用 Pin.IN / Pin.OPEN_DRAIN
led.on(); led.off(); led.toggle()
print(led.value()); led.value(1)
# pull：Pin.PULL_NONE / PULL_UP / PULL_DOWN

adc = ADC("P10")                   # 12 位；P10-P17 / P00-P07 / P60-P62
print(adc.read(), adc.read_u16())

pwm = PWM("P10", freq=1000, duty_u16=32768)
pwm.freq(2000); print(pwm.freq())
pwm.duty_u16(65535); print(pwm.duty_u16())
pwm.deinit()

uart = UART(1, baudrate=115200)    # 默认 UART1 TX=P37 RX=P36；id 1..8
uart.write("hello")                 # 返回写入字节数
print(uart.any())
data = uart.read(1)                # 非阻塞，返回 list[int]；无数据返回 []
if data:
    uart.write(data)
all_data = uart.read(None)         # 读取当前所有可用字节（上限 65535）
uart2 = UART(2, 115200, tx="P11", rx="P10")  # 可选自定义 tx/rx 引脚
```

- `UART(id, baudrate=115200, tx=None, rx=None)`：`id` 支持 **1..8**；不指定 `tx`/`rx` 时使用
  各 UART 的默认引脚组：UART1 P3.7/P3.6、UART2 P1.1/P1.0、UART3 P0.1/P0.0、UART4 P0.3/P0.2、
  UART5 P0.5/P0.4、UART6 P0.7/P0.6、UART7 P5.1/P5.0、UART8 P5.3/P5.2（UART8 默认 RX P5.2
  与核心板蓝色 LED 复用，注意冲突）。自定义引脚必须属于同一复用组；UART3 的 PB6/PB7 与
  UART4 的 PC0/PC1 组未提供，非法或不匹配的引脚会抛 `unsupported UART pin/id`。
- `UART.write(data)` 支持 `str` 或 `list/tuple[int]`（字节值须 0..255），返回写入长度；底层
  使用逐飞库的 DMA 单字节查询方式，阻塞发送，仅有 1 字节预取缓存，无接收 FIFO/中断缓冲。
- `UART.read([n])`：默认读 1 字节；`read(n)` 最多读 `n` 字节；`read(None)` 持续读取直到当前
  接收为空（上限 65535 字节）。非阻塞，返回 `list[int]`，无数据返回 `[]`。
- **目标端 `UART.any()` 仅有 1 字节预取缓存，只会返回 0 或 1**；不能用 `while uart.any():`
  判断全部待读数据，请改用 `uart.read(None)` 或指定长度（主机模拟器 `any()` 返回缓冲字节数）。
- UART1..8 波特率发生器分别使用 TIM1..TIM8。

### 7.3 硬件 SPI1 / SPI2（固定引脚）

> 仅实现主机模式，引脚固定为每路一个通道：
> - **SPI(1) / `SPI1_CH1`**：**SCK = P1.5，MOSI = P1.3，MISO = P1.4**
> - **SPI(2) / `SPI2_CH4`**：**SCK = P8.3，MOSI = P8.1，MISO = P8.2**
>
> W25Qxx 文件系统后端（最低 W25Q16）使用 **SPI(2)**（另加 CS=P6.4），不占用 SPI1/I2C1 引脚；
> 挂载期间 SPI2 与 P6.4 被文件系统占用，不要同时驱动其它 SPI2 设备；默认内部 Flash 文件系统
> 不占用 SPI 引脚。

```python
from machine import SPI
spi = SPI(1, baudrate=1000000, mode=0)   # id 支持 1 或 2；mode 0..3；baudrate > 0
spi.write("abc")          # 发送 str 或 list/tuple[int]（字节 0..255）；返回字节数
data = spi.read(4)        # 返回 list[int]（发送 0xFF 采样）；n 最大 4096

spi2 = SPI(2, baudrate=1000000, mode=0)  # P8.3(SCK)/P8.1(MOSI)/P8.2(MISO)
```

- SPI 仅支持硬件主机模式，引脚固定不可配置：SPI(1)=P1.5/P1.3/P1.4，SPI(2)=P8.3/P8.1/P8.2；
  无软件 SPI、无 DMA、无自动片选/事务 API，`write` 逐字节阻塞发送。
- `SPI.read(n)` 的 `n` 须为 0..4096（`0` 返回 `[]`）；`SPI.write` 支持 `str`/`list`/`tuple[int]`，
  逐字节校验 0..255，返回发送字节数。
- **限制**：SPI1 与 I2C1 共用 P1.5/P1.4，不能同时使用；SPI2 不受影响。外接 W25Qxx 文件系统
  挂载时 SPI2/P6.4 被占用。

### 7.4 硬件 I2C1（固定引脚）

> 仅实现 **I2C1 主机**，固定引脚 **SCL = P1.5，SDA = P1.4**（`I2C_S=00`）。与 SPI1 共用
> P1.5/P1.4，因此 SPI1 与 I2C1 不要同时使用；SPI2（P8.1/P8.2/P8.3）不受影响。
> 模块检测地址 ACK，NACK/超时会报错。

```python
from machine import I2C
i2c = I2C(1, freq=100000)    # id 仅支持 1
print(i2c.scan())            # 返回 ACK 的 7 位地址 list[int]
i2c.writeto(0x50, "hello")   # addr, str 或 list[int]
data = i2c.readfrom(0x50, 4) # 返回 list[int]
```

仅支持主机轮询模式；不提供 `writeto_mem/readfrom_mem`（可用 `writeto`+`readfrom` 组合）。
`I2C.readfrom(addr, n)` 的 `n` 上限为 4096 字节；底层无中断/从机模式。

### 7.5 定时器中断回调（TIM9 / TIM10）

```python
from machine import Timer

cnt = 0
def tick_cb():
    global cnt
    cnt += 1

tm9 = Timer(9, period=100, callback=tick_cb)
try:
    tm10 = Timer(10, period_ms=50, callback=tick_cb)
    try:
        import time
        for i in range(100):
            time.sleep_ms(10)
        print(cnt)
    finally:
        tm10.deinit()
finally:
    tm9.deinit()
```

- 仅 **TIM9、TIM10** 可用（TIM0 用于 1ms 系统 tick，TIM1..8 留给 UART）
- `period` / `period_ms` 1..2000 ms（96MHz 下约 2s 是上限）
- **回调不在中断现场直接执行 Python**：ISR 只置挂起位，解释器在语句/循环/函数入口的
  安全点调用 Python 回调，因此回调是串行、非抢占的；`time.sleep_ms()` 返回后及
  `while`/`for` 每轮都会派发挂起回调。回调无参数；回调里的异常会抛到当前执行流。
- 同一路在两次派发之间的多个溢出会合并。回调执行期间新产生的事件留到主程序下一次检查时处理。
- `Timer.deinit()` 停止定时器并释放回调引用。软复位会停止全部定时器。
- 启动时会回读运行位、时钟模式和中断使能位，检查失败会报 `timer start failed`。回读通过仅表明配置生效，仍需检查回调计数。

### 7.6 文件系统与编辑器对接

内部 Flash 与 W25Qxx 版默认启用 `open()` 和 `os` 文件接口。两者共用原有 `fs` 数据和根目录的 `main.py`，无需转换磁盘格式。诊断版只允许读取，写模式报 `OSError`，错误码为 30。

```python
import os
os.mkdir('/src')                     # 在空卷上运行一次
with open('/src/a.py', 'x', encoding='utf-8') as f:
    f.write("print('你好')\n")
with open('/src/a.py', 'rb') as f:
    print(f.read(256).hex())
for entry in os.ilistdir('/src'):
    print(repr(entry))
print(os.stat('/src/a.py')[6])       # 文件字节数
print(os.statvfs('/')[6])            # 空闲槽位数
```

| 接口 | 行为 |
|---|---|
| `open(file, mode='r')` | `r` 读已有文件，`w` 立即清空或创建，`a` 每次写到末尾，`x` 独占新建。可加 `+` 读写及 `b` 二进制或 `t` 文本 |
| `read(n)`、`readline(n)`、`readlines()`、`for line in f` | 文本为 UTF-8，`n` 按字符计，二进制返回 `bytes`。到末尾返回空字符串或空字节串。省略 `n` 的 `read()` 必须能将剩余内容放进堆 |
| `write(data)`、`seek(offset, whence)`、`tell()`、`truncate(size)` | 文本写返回字符数，二进制写返回字节数。位置和文件长度始终按字节计，`whence` 为 0/1/2，分别相对开头、当前位置、末尾。文本定位须对齐 UTF-8 边界 |
| `flush()`、`close()`、`closed`、`name`、`mode` | 写操作同步提交。`with` 退出时关闭，含异常及提前返回。一个文件可有多个读句柄，写句柄排他 |
| `os.listdir()`、`os.ilistdir()` | 可传目录路径。前者返回名称列表，后者返回可遍历的 `(name, type, 0, size)` 列表。普通文件类型 `0x8000`，目录 `0x4000` |
| `os.stat(path)`、`os.statvfs('/')` | 均返回十元组。`stat` 的 `[0]` 为模式，`[6]` 为字节数，三个时间戳均为 0。`statvfs` 的 `[0]` 为块大小，`[2]` 为总块数，`[3]` 为空闲块数，`[6]` 为空闲槽位 |
| `os.getcwd/chdir/mkdir/rmdir/rename/remove/unlink/sync` | 支持 `/`、相对路径、`.`、`..`。只删除空目录。改名同步更新子路径，目标已存在会拒绝覆盖。软复位释放句柄，工作目录回到 `/` |

**路径和容量**　根目录不占槽。文件及子目录合计 16 槽，每个子目录占一个以 `/` 结尾的零长度目录项。去除开头的 `/` 后，完整路径按 UTF-8 计算，文件最多 23 字节，目录最多 22 字节，不能含 NUL。旧 `fs` 使用扁平名称，绕过工作目录，避免用它直接修改目录标记。内置版需要连续扇区，外接版各槽容量独立，空闲块总数不能保证一次写入一定成功。

#### VS Code 插件通过 raw REPL 传输

1. 串口进入 `Ctrl-A` 后等待 raw 提示符 `>`。同一会话内逐条发送源码，每条以 `Ctrl-D` 结束。普通 raw 先接收 `OK`，再按 `stdout + 0x04 + stderr + 0x04 + >` 收取结果。raw-paste 发 `05 41 01` 协商，按返回的窗口和 `0x01` 流控发送，结束应答是 `0x04`。每条命令检查错误帧。传输中不要发送空命令加 `Ctrl-D`，这会软复位。
2. 浏览目录时逐项 `print(repr(entry))`，避免整个列表超过普通 `repr` 缓冲。路径作为转义后的 Python 字符串字面量传入。上传用 `bytes` 字面量，每块建议 256～1024 字节，最大解码字面量 1024 字节。将任意字节编码为 `\xHH` 可避开串口控制字符。下载可用 `.hex()` 返回 ASCII，读到空行为止。

```python
# 下列各行依次作为独立 raw 命令执行，保持同一个解释器会话
f = open('/.tmp1', 'xb')
print(f.write(b'\x00\x04\xff'))     # 每块核对实际写入长度
f.close()
f = open('/.tmp1', 'rb')
print(f.read(256).hex())              # 重复这一行，第一次输出 0004ff
f.close()
```

3. 保存已有文件时，先用 `xb` 写唯一临时文件，关闭并读回比对。把原文件改为未占用的备份名，再把临时文件改为目标名，确认后移除备份。第二次改名失败时恢复备份。传输中断后先关闭遗留句柄，检查临时文件和备份再重试。多次更名不具备断电原子性，槽位或空间不足时应保留原件并提示用户。
4. `except OSError as e` 可读 `e.errno`、`e.args`。常见错误有 `2 ENOENT`、`5 EIO`（含挂载失败）、`16 EBUSY`、`17 EEXIST`、`20 ENOTDIR`、`21 EISDIR`、`27 EFBIG`、`28 ENOSPC`、`30 EROFS`、`36 ENAMETOOLONG`、`39 ENOTEMPTY`。收到 `EIO` 时保留错误，不能当空目录处理。完成后用 `Ctrl-B` 退出 raw。

#### 原有 `fs` 整文件接口

文件系统后端由 `src/mpy_config.h` 中的 `MP_FS_BACKEND` 在编译期选择，Python API 一致：

```python
import fs
fs.mount()                      # 挂载/初始化（失败设置错误）
print(fs.list())                # list[str] 文件名
fs.write("hello.txt", "hello")  # 写入（同名覆盖；满 16 文件时仍可覆盖已有文件）
print(fs.read("hello.txt"))     # str
fs.write("main.py", "print('boot ok')\n")  # 上电自动运行
fs.remove("hello.txt")          # 删除并释放槽位/扇区
```

**防误格式化 / 安全挂载（两种后端一致）：**

- 两种后端都**没有 `fs.format()`**，也**不会**对非空白未知介质自动格式化。
- 只有目录区**全部为 0xFF（空白）**且魔数无效时，首次挂载才初始化新目录（内部后端写
  `MPFS2`，W25Q 写 `W25FS1`）。
- 若目录区有非 0xFF 数据但魔数不匹配（例如其它后端的数据、已有文件系统或损坏数据），
  `fs.mount()` 失败并保留原数据。内部后端报 `unknown EEPROM directory`，W25Q 报
  `W25Qxx not found`。启动时静默跳过 `main.py`。先备份并核对介质内容，避免擦除未知数据。
- 内部后端在挂载时校验 `start` 和 `count`，越界报 `invalid directory entry`。
  读取时才检查文件大小是否超过已分配扇区，越界报 `corrupt file`。
- 内部常规版首次挂载时仅在目录前 456 字节全部为 `0xFF` 时直接写入新目录，省去一次扇区擦除。
  后续写入文件或删除文件时仍会擦除整个目录扇区。初始化 IAP、读取目录、首次写入目录失败分别报
  `IAP init failed`、`IAP directory read failed`、`directory init failed`。

**只读诊断**　已运行常规固件时先用 `import fs; print(len(fs.list()))` 检查已挂载目录。
普通 `fs.mount()` 遇空白目录会写入。若需保留故障现场，先备份 EEPROM，确认芯片现有硬件选项允许保留
用户区，并检查 STC-ISP 的 EEPROM 缓冲区。下载程序本身可能擦除或覆盖 EEPROM，无法确认时请勿重刷。

`python tools/keil/build.py --fs-probe` 生成独立诊断固件。仅此版本提供 `fs.probe()` 和 `fs.probe_end()`。
前者返回 `MPFS2 OK`、`blank EEPROM directory` 或具体失败信息，成功时挂载只读目录。
后者返回配置范围最后一个字节的 IAP 读取是否成功，不能据此推断可写容量。
诊断版不创建目录、不运行 `main.py`，`fs.write()` 和 `fs.remove()` 均报 `read-only probe`。

#### 默认：内部 Flash/EEPROM（`MP_FS_BACKEND = MP_FS_INTERNAL`）

- **无需外接 W25Qxx**；使用芯片内部 Data Flash/EEPROM（IAP 寄存器读/写/擦除）
- 默认预留 `FC:2800 .. FC:67FF` 共 **16 KiB**（`MP_INTERNAL_FLASH_SECTORS = 32`，
  每扇区 512 字节）；固件代码/常量基址由构建脚本自动移到 `FC:6800`
- 布局：扇区 0 为 512 字节目录（魔数 `MPFS2` + 16 个 28 字节目录项），其余 31 个扇区
  由文件**动态连续分配**，删除时释放；最大单文件 `(sectors-1) * 512` 字节（默认 15.5 KiB），
  连续分配可能产生碎片
- 16 个文件槽；存储名 1..23 字节（不能含 NUL），旧 `fs` 接口按 `str` 处理；同名覆盖即使
  16 槽已满也可用，删除后槽位可复用
- 写入前自动按 512 字节扇区擦除；整文件重写时分配可忽略旧文件占用、复用旧扇区
- **硬件选项**：STC-ISP 中 EEPROM 大小须与构建日志的预留值一致（默认 16 KB），修改后
  断电重新上电生效；IAP 操作失败（如选项未配置）时 `fs.mount()` 报错并安全跳过
- **上电自运行**：启动时挂载内部文件系统，若存在 `main.py`，在打印横幅后执行它，然后
  进入 REPL（无限循环可按 `Ctrl-C` 中断）；`main.py` 出错打印 `main.py: <错误>` 后继续，
  下一轮 REPL 可正常使用；目录未知/空白无 `main.py` 时静默跳过
- 若把预留改大/改小：修改 `MP_INTERNAL_FLASH_SECTORS`（2..128），重新构建并同步设置
  STC-ISP 的 EEPROM 大小；构建脚本会自动更新链接代码基址

#### 可选：外接 W25Qxx（`MP_FS_BACKEND = MP_FS_W25Q64`，最低 W25Q16）

需要将 `src/mpy_config.h` 中 `MP_FS_BACKEND` 改为 `MP_FS_W25Q64` 并重新编译（或
`build.py --fs w25qxx`）。使用 SPI2_CH4（SCK=P8.3/MOSI=P8.1/MISO=P8.2）与 GPIO 片选 P6.4，
芯片用户 EEPROM 设为 **2 KB**（代码基址 `FC:3000`）。

| W25Qxx 引脚 | STC32G144K246 |
|---|---|
| `/CS` | **P6.4**（GPIO 输出） |
| `DO (MISO)` | **P8.2**（MISO2） |
| `DI (MOSI)` | **P8.1**（MOSI2） |
| `/SCLK` | **P8.3**（SCLK2） |
| `VCC` | 3.3V |
| `GND` | GND |

- 扇区 0 为目录（8 字节魔数 `W25FS1` + 16 个 32 字节目录项），16 个固定槽位，
  每槽 16 个 4 KiB 扇区 = **64 KiB**；槽位 i 数据起始扇区 = `1 + i*16`
- 支持 Winbond W25Q 系列（JEDEC `0xEF4015..0xEF401F`，**最低 W25Q16（2 MiB）**；
  W25Q16/32/64/128 等均可），实际只用目录扇区 + 16 槽 × 64 KiB（约 1 MiB + 4 KiB）
- 16 个固定槽位，存储名 1..23 字节（不能含 NUL），旧 `fs` 接口按 `str` 处理；同名覆盖
  即使 16 槽已满也可用，删除后槽位可复用；单文件最大 65,535 字节（目录中大小字段为
  `uint16_t`），写入按 4 KiB 扇区擦除
- 未接 W25Q、接线/ID 不对或容量低于 W25Q16 时：`fs.mount()` 报 `W25Qxx not found`，
  自启动静默跳过（P8.1/P8.2/P8.3/P6.4 仍可作普通 GPIO/SPI 使用）；非空白未知目录同样
  拒绝挂载且不擦除

> 若要完全禁用文件系统，可在 `mpy_config.h` 设 `MP_FS_BACKEND = MP_FS_NONE`。

### 7.7 其他模块

```python
import time
time.sleep(0.5); time.sleep_ms(200); time.sleep_us(100)
print(time.ticks_ms(), time.ticks_us(), time.ticks_add(a, b), time.ticks_diff(a, b))

import sys
print(sys.platform)        # "stc32g144k246"
print(sys.byteorder)       # "big"

import math
print(math.sqrt(81), math.floor(2.7), math.ceil(2.1))   # 9.0 2 3

import gc, os
print(gc.mem_free(), gc.mem_alloc())
print(os.sep, os.uname()[0], os.listdir())              # "/" "stc32g" [...]
```

目标端 `time.ticks_us()` 为 1ms 粒度（`ticks_ms()*1000`），不是真正的微秒计时；
`time.ticks_add` / `ticks_diff` 按 32 位无符号回绕语义处理，适用于跨零点/溢出计时。
`float('1.5e2')` 和源码中的 `1.5e2` 均支持科学计数法，十进制指数绝对值上限为 200，实际数值范围受单精度浮点限制。
超出有符号正整数范围的浮点数和绝对值小于 `1e-5` 的非零数使用科学计数法显示。
`math` 不依赖 libm。`sqrt` 按指数选取牛顿迭代初值，`sin/cos/tan`、`exp`、`log/log10`、`pow` 使用单精度近似算法，精度随输入范围变化。`floor/ceil/trunc` 使用浮点转整数。
`math.fmod(x, y)` 对 `y == 0` 抛 `ValueError`，内部按指数对齐的有界算法处理大被除数、
负除数和极小除数。

`gc.collect()` 为空操作（对象采用引用计数回收）；`os` 文件接口使用编译时选择的存储后端。

**`eval()` / `exec()` 与 AST arena**：每次解析先记录当前 AST arena 水位，执行完成、
抛异常或语法错误后回退到该水位，因此循环调用临时 `eval('1+2')` / `exec('x=40')` 不会
累积耗尽 48 KiB arena。**保留限制**：只要在解析/执行中创建了函数对象（`def` 语句），
创建点会调用 `mp_arena_pin()` 固定当前 arena 高水位——该函数所在的整个解析
单元以及此前尚未回收的 AST 都会保留到软复位，以保证已逃逸的函数（存进全局变量、容器、
定时器回调或嵌套 `exec`）的 AST 始终有效。因此反复定义函数（尤其在不同解析单元中）会
单调占用 arena，最终可能触发 `MemoryError`/语法错误，需软复位清空。

---

## 8. 内存模型与运行限制

| 项目 | 配置 |
|---|---|
| 对象堆 | 48 KiB 固定堆（首次适配 + 释放合并），`MP_HEAP_SIZE` |
| AST arena | 48 KiB（每次软复位清空；临时 `eval/exec` 解析回退，创建函数会 pin 高水位） |
| REPL 源码缓冲 | 8 KiB（raw/多行块）；友好行编辑缓冲 512 字节 |
| 函数递归深度 | 24 层（`MP_MAX_DEPTH`） |
| 局部变量 | 每帧 24 个（`MP_MAX_LOCALS`） |
| 全局变量 | 最多 128 个（`MP_MAX_GLOBALS`） |
| 调用参数 | 位置 + 关键字合计最多 16 个（`MP_MAX_ARGS`） |
| 对象回收 | 16 位饱和引用计数（`0xFFFF` 静态对象，`0xFFFE` 饱和）；递归释放 list/tuple/dict/method；不回收循环引用 |
| 目标 EDATA | 15,872 / 16,384 字节（含约 15.5 KiB 硬件栈，Keil 构建） |
| 目标 HDATA（XRAM） | 96 KiB（48 KiB 堆 + 48 KiB AST arena） |
| 目标 XDATA | 内部版 26,593 字节，外接版 26,606 字节，与 HDATA 共享 128 KiB XRAM |
| 目标代码和常量 | 内部版 129,700 字节，外接版 128,328 字节，无文件系统版 109,019 字节。构建参数见第 3.2 节 |

---

## 9. 首次硬件验证清单

**内部 Flash 实测状态**　上一版（107,184 字节）通过了 15,872 字节文件跨扇区读写和软复位保留测试，超限写入保留原文件。USB raw-paste 的 127～4,097 字节边界用例也已通过。该版在 `str(1.5)` 时复位，TIM9/TIM10 回调计数为零，未捕获的异常显示为 `RuntimeError`。内置版（106,535 字节）实板复测已通过这三项，1,021 ms 内 TIM9/TIM10 分别回调 20 次、10 次，连续 500 次嵌套浮点格式化通过。切换镜像后一度报 `internal flash unavailable`。随后一次下载日志显示 EEPROM 从 2 KB 调为 16 KB，COM8 上连续 3 次 `fs.mount()` 返回 `True`，目录为空。故障当时的 EEPROM 内容没有回读，无法确定原始失败分支。本次 VFS 固件已完成主机测试与 Keil 构建，尚未烧录到实体板验证。

在 TIM9、TIM10 空闲时，可运行 `mpremote connect COM8 run tests/board_smoke.py`（按实际串口调整）。脚本不读写文件或引脚，约 1,020 ms 内两路应分别触发约 20 次、10 次，停止后计数应保持不变。随后应看到 `TIMERS PASS`、`1.5` 和 `FLOAT PASS`。在友好 REPL 中分别输入 `a=[];a[0]=7` 和 `import math;math.fmod(2,0)`，应依次显示 `IndexError` 和 `ValueError`。

1. 用 STC-ISP/AiCube-ISP 确认：**CPU 模式 = 32 位 / Source (251 Native)**；
   默认内部 Flash 文件系统需 **EEPROM 大小 = 16 KB**（若改用 W25Qxx 后端则为 2 KB）；
   修改选项后断电重新上电一次。
2. 烧录 `build-keil/out/firmware.hex`（或旧 SDCC 构建的 `build-mpy/firmware.hex`），
   复位后观察是否枚举 `34bf:ff02 STC USB Serial`。
3. 打开 `/dev/ttyACM0`，按回车应出现 `>>> `；输入 `print("hello")` 返回 `hello`。
4. `mpremote connect /dev/ttyACM0 run examples/hello.py` 输出基础语法结果。
5. `examples/blink.py`：核心板蓝色 LED（P5.2）约 200ms 闪烁。
6. `examples/adc_demo.py`（P1.0）、`examples/pwm_led.py`（P1.0）、`examples/uart_echo.py`
   （UART1 P3.7/P3.6）分别验证 ADC、PWM、UART。
7. **内部 Flash 文件系统（默认，无需 W25Qxx）**：运行 `examples/fs_demo.py`：确认
   `fs.mount()` 返回 True，可写入/读回/列出/删除；写入 `main.py` 后复位确认上电自运行；
   断电重新上电后再次读取确认掉电保存；空白介质会自动初始化目录，非空白未知数据拒绝
   挂载且不被擦除。
8. **可选 W25Qxx 后端（最低 W25Q16）**：将 `src/mpy_config.h` 的 `MP_FS_BACKEND` 改为
   `MP_FS_W25Q64`（或 `build.py --fs w25qxx`），重新构建并把芯片 EEPROM 选项改为 2 KB；
   外接 W25Q16/W25Q32/W25Q64/W25Q128 等（CS=P6.4、SCK=P8.3、MOSI=P8.1、MISO=P8.2、
   3.3V/GND），运行 `examples/fs_demo.py` 按相同项目验证（空片自动初始化；非空白未知
   目录会拒绝挂载且不擦除）。
9. SPI1 设备接 P1.5(SCK)/P1.3(MOSI)/P1.4(MISO)/自选 CS 或 SPI2 设备接 P8.3(SCK)/P8.1(MOSI)/
   P8.2(MISO) 验证 `machine.SPI`；I2C1 设备接 P1.5(SCL)/P1.4(SDA)（带上拉）验证
   `I2C.scan/writeto/readfrom`（默认内部 Flash 后端不占用这些引脚；SPI1 与 I2C1 共用
   P1.5/P1.4，不可同时使用）。
10. 运行 `examples/timer_demo.py` 验证 TIM9 周期回调计数增长与 `deinit()` 停止。
11. 发送 `@STCISP#` 验证进入 ISP 下载；或按 P32+复位手动进入。
12. 若启动异常：先确认 CPU 模式是否为 32 位（8051 Binary 模式不执行 251 指令）；再确认
    EEPROM 大小与 `CSEG` 基址匹配（内部 Flash 方案：16 KB / `FC:6800`；W25Qxx 方案：
    2 KB / `FC:3000`）；USB 已枚举但无输出时按回车刷新提示符。

---

## 10. 构建细节与自定义

### 10.1 SDCC 双代码段 / Flash 布局变量

> 新功能开发请优先使用 `tools/keil/build.py`（见 3.2 节）；以下为保留的 SDCC 历史构建选项。

| Makefile 变量 | 默认值 | 说明 |
|---|---|---|
| `MCS251_CSEG_BASE` | 由 `mpy_config.h` 计算（默认 `0xFC6800`） | 主代码段基址；内部 Flash 后端自动加上 EEPROM 预留 |
| `MCS251_CSEG2_BASE` | `0xFF0700` | 第二代码段基址（位于 GSFINAL 之后） |
| `CSEG2_NAMES` | 6 个核心模块 | 编译进 `CSEG2` 的 `src/*.c` |
| `CSEG2_FW_NAMES` | `hal_timer.c` | 编译进 `CSEG2` 的固件文件 |
| `LIBROOT` | 同级逐飞库目录 | 依赖库路径 |
| `MCS251_BIN` | `~/.local/sdcc-mcs251/bin` | MCS-251 工具链目录 |

链接命令通过 `-Wl-b CSEG=...` / `-Wl-b CSEG2=...` 绑定代码段；后处理脚本
`mcs251_firmware.py` 校验复位入口、GSINIT 栈初始化、代码段范围与重叠、XRAM 范围。
历史 SDCC 版本的 Flash 余量仅约 0.9 KiB（主段）/0.5 KiB（CSEG2 顶部），新增功能时优先考虑：

1. 调整 `CSEG2_NAMES` / `CSEG2_FW_NAMES` 平衡两个代码段；
2. 精简功能或错误字符串；
3. 若仍不够，改用 Keil C251 构建（代码密度通常明显高于 SDCC，可能无需双代码段）。

### 10.2 重新生成 PWM 引脚表

```bash
python3 tools/gen_pwm_table.py \
  ../Seekfree_STC32G144K_100Pin_Opensource_Library/sdcc/port/libraries/zf_driver/zf_driver_pwm.h \
  firmware/pwm_table.inc
```

### 10.3 测试

```bash
make test                  # 构建 host 后依次运行 host/Makefile 的 test：
                           #   test_hal / test_repl / test_boot / test_scripts
make -C host test_hal      # HAL 模拟自测（77 checks，-O3）
make -C host test_repl     # friendly/raw/raw-paste REPL 协议单测
make -C host test_boot     # main.py 自启动/错误恢复、未知目录不误格式化、UART read(None)
make -C host test_scripts  # 脚本回归（默认同时跑 mpy_host 与 mpy_host_w25）
```

`make test`（等价于 `make host` 后执行 `host/Makefile` 的 `test`）会构建内部 Flash 版
`host/mpy_host` 与 W25Q 版 `host/mpy_host_w25`，并依次运行：

- `test_hal`：GPIO/ADC/PWM/UART 等 HAL 模拟自测（77 checks）。
- `test_repl`：独立 REPL 状态机单测（友好提示符、块模式、raw REPL、raw-paste 探测与
  128 字节流控、溢出/Ctrl-C/Ctrl-B 等）。
- `test_boot`：分别链接内部 Flash 与 W25Q 后端，验证 `main.py` 自启动、错误报告与恢复、
  缺失 `main.py` 静默；内部后端还验证非空白未知目录不被误格式化；两个后端均验证
  `UART.read(None)`。
- `test_scripts`：默认对 `mpy_host` 与 `mpy_host_w25` 各跑一遍 `tests/run_tests.py`
  （可用 `MPY_HOST=...` 只跑指定二进制），脚本包括 `basic`、`machine_sim`、`advanced`、
  `fs_extra`、`fs_limits`、`features`、`features2`、`exceptions`、`del_unpack`、`time_math`、
  `runtime_limits`、预期失败的 `errors`、内联 `-c` 检查与 REPL 协议测试。

`vfs_*.py` 覆盖文件模式、句柄、文本和二进制、目录、空间与错误码。`test_boot` 也构建只读诊断版，检查写操作被拒绝、原有目录和数据保持不变。`test_repl` 包含 ISP 触发串的分包及 raw 模式隔离测试。

可选的 `mpremote` 集成测试使用进程管道连接模拟器，不访问板子。先构建两种模拟器并在 Python 环境中安装 `mpremote==1.29.0`，再从项目根目录执行以下命令（POSIX shell）。Windows 可将 `MPY_HOST` 设为对应 `.exe` 的完整路径。

```bash
MPY_HOST=host/mpy_host python tests/test_mpremote.py
MPY_HOST=host/mpy_host_w25 python tests/test_mpremote.py
```

测试覆盖 `ls/cp/rm`、中文路径、全部 256 种字节、内置 15,872 字节和外接 65,535 字节文件往返、跨扇区覆盖、扩容搬迁、空间不足及软复位。实际 USB 时序和 Flash 擦写仍需实板确认。

覆盖内容补充：`advanced.py` 覆盖 SPI/I2C/Timer 与外设；`fs_extra.py` 覆盖多扇区读写、
覆盖、删除复用与重挂载持久化；`fs_limits.py` 覆盖 16 文件槽上限、满槽覆盖、删除复用、
23/24 字节文件名限制与重挂载；`time_math.py` 覆盖 `time.ticks_add` 的 32 位回绕与
`math.fmod` 的符号/大数/极小除数/除零；`runtime_limits.py` 覆盖临时 `eval/exec` 的 AST
回收与函数创建后的保留、`str.replace` 的 count、列表越界/自扩展、`sorted(reverse=)`、
`reversed`、`math.fmod` 域错误、`Timer(period_ms=)` 与实例 `type`/`repr`。主机
`host/Makefile` 默认 `-O3`；Keil 固件构建默认 C251 `OPTIMIZE(9,SIZE)` +
`OBJECTADVANCED` + 链接 `NOOVERLAY`（`--optimize speed` 仅供基线对比）。

---

## 11. 与原厂库的关系

- 复用逐飞 STC32G144K 库（Keil 构建用 `third_party/seekfree_repo/.../libraries`，SDCC 构建用
  同级目录 `Seekfree_STC32G144K_100Pin_Opensource_Library/sdcc/`）的：启动代码
  `mcs251_startup.asm`、XFR 访问 `xfr.c`、芯片头/兼容头、驱动 `zf_driver_gpio/adc/pwm/uart/
  delay/usb_cdc.c`、`zf_common_clock.c`、`zf_driver_timer.c`、USB 组件库，以及
  `mcs251_firmware.py` 后处理校验。
- 为节省 Flash，通过 `firmware/override/zf_common_debug.h` 将 `zf_assert` 置空操作，并用
  `zf_compat.c` 提供最小中断开关；不链接原厂 `zf_driver_pit.c`、`zf_common_debug.c`、
  `zf_common_fifo.c` 等大模块；Timer0 tick、TIM9/TIM10、SPI1、I2C1 均为精简寄存器级实现。
- `hal_stc32.c` 中对逐飞库的两个已知问题做了补偿：`gpio_init()` 的 `GPI_PULL_DOWN`
  未置 `PnIE`；`uart_tim_init()` 中 UART2 P84/P85、PA0/PA1 复用条件重复（默认 P10/P11 不受影响）。

---

## 12. 已知限制与后续方向

- **本次 VFS 版本未在真实硬件上烧录验证**（编译、链接、映像校验 + 主机模拟测试通过）；首次上板
  请按第 9 节逐项确认。
- 解释器为 AST 树遍历 + 引用计数，不适合重计算。对象使用 16 位饱和引用计数
  （`0xFFFF` 表示静态对象，`0xFFFE` 饱和后不再递增），释放时递归释放容器元素与
  方法绑定的 `self`；**不回收循环引用**（如 `a = []; a.append(a)`、互相引用的 dict/list），
  `gc.collect()` 为空操作，只有软复位会清空堆。
- **AST 保留限制**：`eval/exec`/REPL 的临时解析在执行后回退 arena，但一旦创建函数对象
  就会 pin 当前 arena 高水位，该解析单元及此前未回收 AST 保留到软复位（详见 7.7 节）；
  大量/反复定义函数会持续占用 48 KiB arena，可能报 `MemoryError`。
- 仍不支持 `bytearray`、`set`、类、lambda、推导式、生成器、通用上下文管理器、`*args`/`**kwargs`、闭包、
  链式比较 Python 语义、切片删除等（完整列表见 6.2 节）。
- 异常实例以字符串表示，异常类名为全局可调用字符串；`ValueError("x")` 构造即抛出；
  `as e` 绑定在 handler 后保留。
- 主机模拟器为 64 位构建，AST 节点比 32 位目标大，因此主机回归脚本按
  `features.py` / `features2.py` 拆分；目标端 48 KiB arena 可容纳更长脚本。
  主机 `mpy_host file.py` 源文件上限 64 KiB。
- `machine.SPI`/`I2C` 引脚固定：SPI(1)=P1.5/P1.3/P1.4，SPI(2)=P8.3/P8.1/P8.2，I2C(1)=
  P1.5/P1.4；SPI1 与 I2C1 共用 P1.5/P1.4 不能同时使用（SPI2 不受影响）。SPI 仅主机、
  逐字节阻塞、无 DMA/自动片选；`SPI.read(n)` 最大 4096 字节，`I2C.readfrom(addr, n)`
  最大 4096 字节。
- `machine.UART`：仅 UART1..8、无硬件流控/接收缓冲，底层逐飞库单字节 DMA 查询，阻塞发送，
  仅有 1 字节预取缓存；目标端 `UART.any()` 仅报告 0/1，读取全部可用数据请用 `UART.read(None)`
  （上限 65535 字节）；自定义 tx/rx 必须同复用组，UART3 PB6/PB7 与 UART4 PC0/PC1 组不支持。
- Timer 回调为主上下文延迟派发、无参数、非抢占；仅 TIM9/TIM10，周期 1..2000ms
  （`period` 或 `period_ms`）。
- 文件系统（双后端可选，均无 `fs.format()`；只有目录区全 0xFF 空白时才自动初始化，
  非空白未知目录拒绝挂载且不覆盖原数据）：
  - 内部 Flash：默认 16 KiB 预留（`MP_INTERNAL_FLASH_SECTORS=32`），目录占 1 扇区，
    其余扇区动态连续分配，存在碎片可能；单文件最大 `(sectors-1)*512`（默认 15.5 KiB），
    文件与目录最多 16 项，存储名 ≤23 字节；目录项越界校验失败会拒绝挂载；
    芯片 EEPROM 选项须与构建日志中的预留大小一致。
  - W25Qxx：**最低 W25Q16**（JEDEC `0xEF4015..0xEF401F`），固定 16 槽 × 64 KiB，单文件
    最大 65,535 字节，需外接芯片并占用 P6.4(CS)/P8.1(MOSI)/P8.2(MISO)/P8.3(SCK)；挂载
    期间这些引脚不可用于其它设备。
- `MP_FS_BACKEND = MP_FS_NONE` 时 `import fs` 失败且不执行 `main.py`；`MP_ENABLE_* = 0`
  可在 `src/mpy_config.h` 中裁剪对应模块/内建/raw-paste 以进一步减小固件。
- `mpremote` 支持板上文件传输，不支持 `mpremote mount`。目录无时间戳，写入和更名缺少断电保护。
- 目标构建以 Keil C251 为主（`tools/keil/build.py`，私有工具副本 + 单字节中断号补丁）；
  默认 `--optimize size` + 链接 `NOOVERLAY`，`speed` 仅作基线；SDCC 双代码段构建仍保留
  但未随完整特性集重新验证，旧版仅剩约 0.5 KiB 余量。
