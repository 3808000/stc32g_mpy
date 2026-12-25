# STC32G MicroPython VS Code 插件

面向 **STC32G144K246 MicroPython 兼容固件**（内部 Flash 或外接 W25Qxx 文件系统后端）的 VS Code 扩展，参考 MicroPython 设备插件的工作流实现：

- 侧边栏 **设备文件** 树：展开设备目录、新建/重命名/删除文件与目录
- **虚拟文件系统**（`stc-mpy:/`）：直接点击设备文件在 VS Code 中打开、编辑并按 `Ctrl+S` 保存回设备
- **上传/下载**：当前文件、资源管理器右键文件/文件夹、设备文件/目录下载；支持进度提示
- **安全上传**：默认先写唯一临时文件并读回逐字节校验，再改名替换目标；内部 Flash 空间不足时提示可直接覆盖写入
- **运行脚本**：通过 raw REPL 在设备 RAM 中执行当前脚本（不占用设备文件槽位），输出到 `STC MicroPython` 输出面板
- **REPL 终端**：在 VS Code 集成终端中打开设备友好 REPL，支持 `Ctrl-C`、`Ctrl-D`、`Ctrl-A/Ctrl-B`
- **设备操作**：选择串口、软复位、硬件复位、设备信息（平台/空闲堆/存储槽位与空闲块）

## 架构

```
VS Code 扩展 (Node.js, 无 npm 依赖)
  ├─ 设备文件树 / 虚拟文件系统 / 终端 Pseudoterminal
  └─ 通过 stdin/stdout JSON 行协议调用 Python 串口桥
        └─ py/mpy_bridge.py（仅 Python 3 标准库，无需 pyserial）
              └─ 串口 raw REPL（Windows ctypes / POSIX termios）
                    └─ open() / os.* 标准 MicroPython VFS 接口
```

插件不需要 `mpremote`、pyserial 或 npm 包；只需要一个可用的 Python 3（3.6+）。Windows 下若没有系统 Python，插件会自动查找常见安装位置，也可以在设置 `stcMpy.pythonPath` 中手动指定。

## 安装

从 [GitHub Releases](https://github.com/3808000/stc32g_mpy/releases) 下载 `stc32g-mpy-0.1.0.vsix`，在 VS Code 1.85 或更高版本的扩展面板中选择「从 VSIX 安装」。插件单独维护版本号，配套固件从 v1.1.0 起支持 VFS。

也可以在本地打包并安装。

```powershell
# 在仓库根目录执行
python vscode-extension/scripts/build_vsix.py
code --install-extension vscode-extension/out/stc32g-mpy-0.1.0.vsix
# 重载 VS Code 窗口
```

如果当前环境的 `python` 命令不可用（例如 WindowsApps 占位符），把 `vscode-extension/scripts/build_vsix.py` 里的 `python` 换成任意可用的 Python 3 解释器执行即可。

也可以在 VS Code 中直接打开 `vscode-extension/` 文件夹并按 `F5` 启动 Extension Development Host。

## 使用前准备

1. 设备烧录启用了 VFS 的固件（`MP_FS_BACKEND` 为内部 Flash 或 W25Qxx，默认已启用 `MP_ENABLE_VFS`）。
2. 确认串口硬件选项匹配（内部版 EEPROM 16 KB / 外接 W25Qxx 版 EEPROM 2 KB），串口在 Windows 下通常为 `COM8`。
3. 点击活动栏 **STC MicroPython** 图标，或命令面板执行 `STC MicroPython: 连接设备`。
4. 若自动检测不到/有多个串口，先执行 `STC MicroPython: 选择串口`，或在设置中填写 `stcMpy.port`（例如 `COM8`）。

## 命令与菜单

| 操作 | 入口 |
|---|---|
| 连接/断开 | 视图标题按钮、状态栏、命令面板 |
| 选择串口 | 命令面板、设备菜单 |
| 打开 REPL 终端 | 视图标题终端图标、设备菜单 |
| 运行当前文件 | 编辑器标题播放按钮、右键菜单、设备 `.py` 文件右键 |
| 上传当前文件 | 编辑器标题/右键、资源管理器右键（沿用工作区相对路径） |
| 上传文件夹 | 资源管理器右键文件夹 |
| 下载文件/目录 | 设备树右键、命令面板 |
| 新建/重命名/删除 | 设备树右键、视图标题新建按钮、命令面板 |
| 软复位/硬件复位/设备信息 | 命令面板、设备菜单 |
| 打开/保存设备文件 | 直接点击设备树中的文件，或 `Ctrl+S` 保存 |

## 设置项

| 设置 | 默认 | 说明 |
|---|---|---|
| `stcMpy.port` | `""` | 串口；留空时自动检测并记住上次选择 |
| `stcMpy.baudrate` | `115200` | 波特率 |
| `stcMpy.pythonPath` | `""` | Python 3 可执行文件；留空自动查找 |
| `stcMpy.autoConnect` | `false` | 启动后自动连接 |
| `stcMpy.softResetOnConnect` | `false` | 连接时先软复位 |
| `stcMpy.uploadPathMode` | `workspaceRelative` | 单文件上传路径：工作区相对路径或根目录 |
| `stcMpy.autoCreateDirectories` | `true` | 自动创建缺失父目录 |
| `stcMpy.verifyUpload` | `true` | 上传后读回逐字节校验 |
| `stcMpy.safeUpload` | `true` | 临时文件 + 校验 + 改名；关闭后直接覆盖 |
| `stcMpy.chunkSize` | `512` | raw REPL 文件块大小（256–1024） |
| `stcMpy.runTimeoutSeconds` | `30` | 运行脚本超时 |

## 固件限制提示

- 文件与目录共享 **16 个槽位**，目录也占一个槽位。
- 存储路径（不含开头 `/`）按 UTF-8 计算：文件路径最多 23 字节，目录路径最多 22 字节；超出时报 `ENAMETOOLONG`。
- 内部 Flash 版总空间约 16 KiB（31 个 512 字节数据扇区，单文件最大 15,872 字节）；外接 W25Qxx 版固定 16 槽 × 64 KiB，单文件最大 65,535 字节。
- 安全上传需要额外空闲空间/槽位；空间不足时插件会提示是否**直接覆盖写入**（会先清空原文件，传输中断可能损坏内容）。
- 打开 REPL 终端期间，文件操作会提示先关闭 REPL 终端（同一串口/设备 raw 模式互斥）。
- 脚本通过 raw REPL 发送，单次源码上限约 8191 字节（UTF-8 字节数）。
- 不支持 `mpremote mount` 类的电脑目录远程挂载。
- 上传文件夹会跳过以 `.` 开头的隐藏文件/目录、`node_modules`、`__pycache__` 和 `build-*` 目录。

## 开发与测试

Python 桥接和 VFS 协议测试（使用仓库主机模拟器，不访问真实设备）：

```powershell
# 在仓库根目录构建两种模拟器，或设置 MPY_HOST 和 MPY_HOST_W25 指向已编译的程序
make -C host mpy_host mpy_host_w25
python vscode-extension/test/test_bridge.py
```

JS 语法检查：

```powershell
node --check vscode-extension/src/extension.js
node --check vscode-extension/src/mpyClient.js
node --check vscode-extension/src/deviceTree.js
node --check vscode-extension/src/virtualFs.js
node --check vscode-extension/src/replTerminal.js
```

模拟 VS Code API 的端到端测试（可指向主机模拟器，不访问真实设备）：

```powershell
$env:TEST_PYTHON = "C:\Path\To\python.exe"
$env:STC_MPY_TEST_PIPE_CMD = "D:\Path\To\host\mpy_host_vfs_int.exe"
node vscode-extension/test/test_extension_mock.js
```

Windows 下该固件的 USB CDC 单次 `WriteFile` 超过 32 字节容易触发驱动超时，桥接层已自动按 32 字节分块写入。
