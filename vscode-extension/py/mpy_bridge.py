#!/usr/bin/env python3
"""Standard-library serial/raw-REPL bridge for the STC32G VS Code extension.

No third-party modules are required.  Two modes are exposed:

  serve                  JSON-lines daemon (used by the VS Code extension)
  ports                  print a JSON array of detected serial ports

The daemon keeps one serial port owner and speaks the firmware's documented
raw REPL protocol.  Binary data is base64 encoded in JSON requests/responses.
"""
from __future__ import annotations

import ast
import base64
import errno as errno_mod
import json
import os
import posixpath
import random
import re
import select
import sys
import threading
import time

VERSION = "0.1.0"
REPL_SRC_MAX = 8191
DEFAULT_CHUNK = 512

IS_WINDOWS = os.name == "nt"


class BridgeError(Exception):
    def __init__(self, message, errno=None, code=None, stdout=None):
        super().__init__(message)
        self.message = message
        self.errno = errno
        self.code = code
        self.stdout = stdout


# ---------------------------------------------------------------------------
# Serial ports
# ---------------------------------------------------------------------------

if IS_WINDOWS:
    import ctypes
    from ctypes import wintypes

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
    GENERIC_READ = 0x80000000
    GENERIC_WRITE = 0x40000000
    OPEN_EXISTING = 3
    PURGE_TXABORT = 0x0001
    PURGE_RXABORT = 0x0002
    PURGE_TXCLEAR = 0x0004
    PURGE_RXCLEAR = 0x0008
    MAXDWORD = 0xFFFFFFFF

    _kernel32.CreateFileW.restype = wintypes.HANDLE
    _kernel32.CreateFileW.argtypes = [
        wintypes.LPCWSTR,
        wintypes.DWORD,
        wintypes.DWORD,
        ctypes.c_void_p,
        wintypes.DWORD,
        wintypes.DWORD,
        wintypes.HANDLE,
    ]
    _kernel32.WriteFile.restype = wintypes.BOOL
    _kernel32.WriteFile.argtypes = [
        wintypes.HANDLE,
        ctypes.c_void_p,
        wintypes.DWORD,
        ctypes.POINTER(wintypes.DWORD),
        ctypes.c_void_p,
    ]
    _kernel32.ReadFile.restype = wintypes.BOOL
    _kernel32.ReadFile.argtypes = [
        wintypes.HANDLE,
        ctypes.c_void_p,
        wintypes.DWORD,
        ctypes.POINTER(wintypes.DWORD),
        ctypes.c_void_p,
    ]
    _kernel32.CloseHandle.restype = wintypes.BOOL
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel32.SetupComm.restype = wintypes.BOOL
    _kernel32.SetupComm.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.DWORD]
    _kernel32.PurgeComm.restype = wintypes.BOOL
    _kernel32.PurgeComm.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    _kernel32.GetCommState.restype = wintypes.BOOL
    _kernel32.GetCommState.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    _kernel32.SetCommState.restype = wintypes.BOOL
    _kernel32.SetCommState.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    _kernel32.SetCommTimeouts.restype = wintypes.BOOL
    _kernel32.SetCommTimeouts.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    _kernel32.EscapeCommFunction.restype = wintypes.BOOL
    _kernel32.EscapeCommFunction.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    CLRRTS = 4
    CLRDTR = 6

    class _DCB(ctypes.Structure):
        _fields_ = [
            ("DCBlength", wintypes.DWORD),
            ("BaudRate", wintypes.DWORD),
            ("fBinary", wintypes.DWORD, 1),
            ("fParity", wintypes.DWORD, 1),
            ("fOutxCtsFlow", wintypes.DWORD, 1),
            ("fOutxDsrFlow", wintypes.DWORD, 1),
            ("fDtrControl", wintypes.DWORD, 2),
            ("fDsrSensitivity", wintypes.DWORD, 1),
            ("fTXContinueOnXoff", wintypes.DWORD, 1),
            ("fOutX", wintypes.DWORD, 1),
            ("fInX", wintypes.DWORD, 1),
            ("fErrorChar", wintypes.DWORD, 1),
            ("fNull", wintypes.DWORD, 1),
            ("fRtsControl", wintypes.DWORD, 2),
            ("fAbortOnError", wintypes.DWORD, 1),
            ("fDummy2", wintypes.DWORD, 17),
            ("wReserved", wintypes.WORD),
            ("XonLim", wintypes.WORD),
            ("XoffLim", wintypes.WORD),
            ("ByteSize", wintypes.BYTE),
            ("Parity", wintypes.BYTE),
            ("StopBits", wintypes.BYTE),
            ("XonChar", ctypes.c_char),
            ("XoffChar", ctypes.c_char),
            ("ErrorChar", ctypes.c_char),
            ("EofChar", ctypes.c_char),
            ("EvtChar", ctypes.c_char),
            ("wReserved1", wintypes.WORD),
        ]

    class _COMMTIMEOUTS(ctypes.Structure):
        _fields_ = [
            ("ReadIntervalTimeout", wintypes.DWORD),
            ("ReadTotalTimeoutMultiplier", wintypes.DWORD),
            ("ReadTotalTimeoutConstant", wintypes.DWORD),
            ("WriteTotalTimeoutMultiplier", wintypes.DWORD),
            ("WriteTotalTimeoutConstant", wintypes.DWORD),
        ]


def _win_error(message):
    err = ctypes.get_last_error()
    try:
        detail = ctypes.FormatError(err).strip()
    except Exception:
        detail = ""
    if detail:
        return BridgeError("%s: %s (WinError %d)" % (message, detail, err))
    return BridgeError("%s (WinError %d)" % (message, err))


class SerialTransport:
    """Minimal blocking serial port wrapper (Windows ctypes, POSIX termios)."""

    def __init__(self, port, baud=115200):
        self.port = port
        self.baud = int(baud)
        self._handle = None
        self._fd = None
        self._open()

    def _open(self):
        if IS_WINDOWS:
            name = self.port
            if name.upper().startswith("COM"):
                name = "\\\\.\\" + name
            handle = _kernel32.CreateFileW(
                name,
                GENERIC_READ | GENERIC_WRITE,
                0,
                None,
                OPEN_EXISTING,
                0,
                None,
            )
            if handle in (None, INVALID_HANDLE_VALUE):
                raise _win_error("无法打开串口 %s" % self.port)
            self._handle = handle
            try:
                _kernel32.SetupComm(handle, 4096, 4096)
                timeouts = _COMMTIMEOUTS()
                timeouts.ReadIntervalTimeout = MAXDWORD
                timeouts.ReadTotalTimeoutMultiplier = MAXDWORD
                timeouts.ReadTotalTimeoutConstant = 30
                timeouts.WriteTotalTimeoutMultiplier = 0
                timeouts.WriteTotalTimeoutConstant = 2000
                if not _kernel32.SetCommTimeouts(handle, ctypes.byref(timeouts)):
                    raise _win_error("设置串口超时失败")
                dcb = _DCB()
                dcb.DCBlength = ctypes.sizeof(_DCB)
                if not _kernel32.GetCommState(handle, ctypes.byref(dcb)):
                    raise _win_error("读取串口配置失败")
                dcb.BaudRate = self.baud
                dcb.fBinary = 1
                dcb.fParity = 0
                dcb.fOutxCtsFlow = 0
                dcb.fOutxDsrFlow = 0
                dcb.fDtrControl = 1
                dcb.fDsrSensitivity = 0
                dcb.fTXContinueOnXoff = 0
                dcb.fOutX = 0
                dcb.fInX = 0
                dcb.fErrorChar = 0
                dcb.fNull = 0
                dcb.fRtsControl = 1
                dcb.fAbortOnError = 0
                dcb.ByteSize = 8
                dcb.Parity = 0
                dcb.StopBits = 0
                if not _kernel32.SetCommState(handle, ctypes.byref(dcb)):
                    raise _win_error("设置串口参数失败")
                _kernel32.PurgeComm(
                    handle,
                    PURGE_TXABORT | PURGE_RXABORT | PURGE_TXCLEAR | PURGE_RXCLEAR,
                )
            except Exception:
                _kernel32.CloseHandle(handle)
                self._handle = None
                raise
            return

        try:
            import termios
        except ImportError:
            raise BridgeError("当前平台不支持串口访问")
        fd = os.open(self.port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            attrs = termios.tcgetattr(fd)
            attrs[0] = 0  # iflag
            attrs[1] = 0  # oflag
            attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL  # cflag
            attrs[3] = 0  # lflag
            speed = getattr(termios, "B%d" % self.baud, None)
            if speed is None:
                raise BridgeError("不支持的波特率: %d" % self.baud)
            attrs[4] = speed
            attrs[5] = speed
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 0
            termios.tcsetattr(fd, termios.TCSANOW, attrs)
            termios.tcflush(fd, termios.TCIFLUSH)
        except Exception:
            os.close(fd)
            raise
        self._fd = fd

    def write(self, data):
        if isinstance(data, str):
            data = data.encode("utf-8")
        data = bytes(data)
        if not data:
            return
        if IS_WINDOWS:
            if self._handle is None:
                raise BridgeError("串口未打开")
            off = 0
            # The STC CDC endpoint exposes a 32-byte OUT window on this board;
            # larger single WriteFile calls block until the driver times out.
            max_chunk = 32 if len(data) > 32 else len(data)
            while off < len(data):
                part = data[off : off + max_chunk]
                buf = (ctypes.c_ubyte * len(part)).from_buffer_copy(part)
                written = wintypes.DWORD()
                if not _kernel32.WriteFile(
                    self._handle, buf, len(part), ctypes.byref(written), None
                ):
                    raise _win_error("串口写入失败")
                if written.value == 0:
                    raise BridgeError("串口写入超时")
                off += written.value
                if off < len(data):
                    time.sleep(0.002)
            return
        fd = self._fd
        if fd is None:
            raise BridgeError("串口未打开")
        view = memoryview(data)
        while view:
            try:
                n = os.write(fd, view)
            except BlockingIOError:
                select.select([], [fd], [], 2.0)
                continue
            except OSError as exc:
                raise BridgeError("串口写入失败: %s" % exc)
            view = view[n:]

    def read(self, size=4096, timeout=0.05):
        if IS_WINDOWS:
            if self._handle is None:
                raise BridgeError("串口未打开")
            buf = ctypes.create_string_buffer(size)
            got = wintypes.DWORD()
            if not _kernel32.ReadFile(
                self._handle, buf, size, ctypes.byref(got), None
            ):
                err = ctypes.get_last_error()
                raise _win_error("串口读取失败")
            return buf.raw[: got.value]
        fd = self._fd
        if fd is None:
            raise BridgeError("串口未打开")
        try:
            ready, _, _ = select.select([fd], [], [], max(0.0, timeout))
        except (OSError, ValueError) as exc:
            raise BridgeError("串口读取失败: %s" % exc)
        if not ready:
            return b""
        try:
            return os.read(fd, size)
        except BlockingIOError:
            return b""
        except OSError as exc:
            raise BridgeError("串口读取失败: %s" % exc)

    def close(self):
        if IS_WINDOWS:
            if self._handle is not None:
                try:
                    # Release flow-control lines like pyserial before closing.
                    try:
                        _kernel32.EscapeCommFunction(self._handle, CLRRTS)
                        _kernel32.EscapeCommFunction(self._handle, CLRDTR)
                    except Exception:
                        pass
                    _kernel32.CloseHandle(self._handle)
                finally:
                    self._handle = None
        else:
            if self._fd is not None:
                try:
                    os.close(self._fd)
                finally:
                    self._fd = None


class PipeTransport:
    """Test-only transport backed by a child process's stdin/stdout pipes."""

    def __init__(self, argv):
        import subprocess
        import threading

        self.proc = subprocess.Popen(
            argv,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            bufsize=0,
        )
        self._cond = threading.Condition()
        self._buf = bytearray()
        self._eof = False
        self._thread = threading.Thread(target=self._reader, daemon=True)
        self._thread.start()

    def _reader(self):
        fd = self.proc.stdout.fileno()
        try:
            while True:
                chunk = os.read(fd, 4096)
                if not chunk:
                    break
                with self._cond:
                    self._buf.extend(chunk)
                    self._cond.notify_all()
        finally:
            with self._cond:
                self._eof = True
                self._cond.notify_all()

    def write(self, data):
        data = bytes(data)
        self.proc.stdin.write(data)
        self.proc.stdin.flush()

    def read(self, size=4096, timeout=0.05):
        deadline = time.monotonic() + max(0.0, timeout)
        with self._cond:
            while not self._buf and not self._eof:
                remain = deadline - time.monotonic()
                if remain <= 0:
                    return b""
                self._cond.wait(remain)
            if not self._buf:
                return b""
            take = min(size, len(self._buf))
            out = bytes(self._buf[:take])
            del self._buf[:take]
            return out

    def close(self):
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        if self.proc.poll() is None:
            try:
                self.proc.terminate()
                self.proc.wait(timeout=2)
            except Exception:
                try:
                    self.proc.kill()
                except Exception:
                    pass
        try:
            self.proc.stdout.close()
        except Exception:
            pass


def list_ports():
    ports = []
    if IS_WINDOWS:
        try:
            import winreg

            with winreg.OpenKey(
                winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DEVICEMAP\SERIALCOMM"
            ) as key:
                i = 0
                while True:
                    try:
                        name, value, _ = winreg.EnumValue(key, i)
                    except OSError:
                        break
                    if isinstance(value, str):
                        ports.append(value)
                    i += 1
        except OSError:
            pass
        ports = sorted(
            set(ports),
            key=lambda p: (
                0,
                int(p[3:]),
                p,
            )
            if p.upper().startswith("COM") and p[3:].isdigit()
            else (1, 0, p),
        )
        return ports

    import glob

    patterns = (
        "/dev/ttyACM*",
        "/dev/ttyUSB*",
        "/dev/cu.usbmodem*",
        "/dev/cu.usbserial*",
    )
    seen = set()
    for pattern in patterns:
        for path in sorted(glob.glob(pattern)):
            if path not in seen:
                seen.add(path)
                ports.append(path)
    return ports


# ---------------------------------------------------------------------------
# Raw REPL protocol
# ---------------------------------------------------------------------------


def normalize_path(path):
    if path is None:
        path = "/"
    path = str(path).replace("\\", "/")
    if not path.startswith("/"):
        path = "/" + path
    path = posixpath.normpath(path)
    if not path.startswith("/"):
        path = "/" + path
    return path


def join_remote(parent, name):
    if parent == "/":
        return "/" + name
    return parent.rstrip("/") + "/" + name


def py_quote(text):
    """Python string literal using only syntax supported by the firmware."""
    out = ["'"]
    for ch in text:
        code = ord(ch)
        if ch == "\\":
            out.append("\\\\")
        elif ch == "'":
            out.append("\\'")
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif code < 0x20 or code == 0x7F:
            out.append("\\x%02x" % code)
        else:
            out.append(ch)
    out.append("'")
    return "".join(out)


def bytes_literal(data):
    """Compact bytes literal: printable ASCII stays literal, others escaped."""
    out = ["b'"]
    for b in data:
        if b == 0x5C:
            out.append("\\\\")
        elif b == 0x27:
            out.append("\\'")
        elif 0x20 <= b <= 0x7E:
            out.append(chr(b))
        elif b == 0x0A:
            out.append("\\n")
        elif b == 0x0D:
            out.append("\\r")
        elif b == 0x09:
            out.append("\\t")
        else:
            out.append("\\x%02x" % b)
    out.append("'")
    return "".join(out)


def _error_from_stderr(stderr_bytes, stdout_bytes=b""):
    text = stderr_bytes.decode("utf-8", "replace").replace("\r\n", "\n").strip()
    match = re.search(r"OSError: \[Errno (\d+)\] ([A-Z0-9_]+)", text)
    if match:
        return BridgeError(
            text, int(match.group(1)), match.group(2), stdout=stdout_bytes
        )
    return BridgeError(text or "设备返回错误", stdout=stdout_bytes)


class RawRepl:
    def __init__(self, transport, debug=None):
        self.t = transport
        self._buf = bytearray()
        self.in_raw = False
        self.debug = debug

    # --- low level byte helpers ---
    def _log(self, direction, data):
        if self.debug:
            try:
                self.debug(direction, bytes(data))
            except Exception:
                pass

    def write(self, data):
        if isinstance(data, str):
            data = data.encode("utf-8")
        self._log("tx", data)
        self.t.write(data)

    def _read_chunk(self, timeout):
        chunk = self.t.read(4096, min(max(timeout, 0.005), 0.05))
        if chunk:
            self._log("rx", chunk)
            self._buf.extend(chunk)
        return bool(chunk)

    def read_exact(self, n, timeout=5.0):
        deadline = time.monotonic() + timeout
        while len(self._buf) < n:
            remain = deadline - time.monotonic()
            if remain <= 0:
                raise BridgeError(
                    "等待设备响应超时（需要 %d 字节，收到 %r）"
                    % (n, bytes(self._buf[-100:]))
                )
            self._read_chunk(remain)
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

    def read_until(self, marker, timeout=5.0):
        if isinstance(marker, str):
            marker = marker.encode("utf-8")
        deadline = time.monotonic() + timeout
        while True:
            idx = self._buf.find(marker)
            if idx != -1:
                end = idx + len(marker)
                out = bytes(self._buf[:end])
                del self._buf[:end]
                return out
            remain = deadline - time.monotonic()
            if remain <= 0:
                raise BridgeError(
                    "等待 %r 超时；已收到 %r" % (marker, bytes(self._buf[-160:]))
                )
            self._read_chunk(remain)

    def drain(self, duration=0.08):
        self._buf.clear()
        end = time.monotonic() + duration
        while time.monotonic() < end:
            if not self.t.read(4096, 0.02):
                break

    # --- raw REPL lifecycle ---
    def enter_raw(self, soft_reset=False, timeout=5.0):
        self.write(b"\r\x03")
        time.sleep(0.05)
        self.drain(0.10)
        self.write(b"\r\x01")
        try:
            self.read_until(b"raw REPL; CTRL-B to exit\r\n>", timeout=timeout)
        except BridgeError as exc:
            raise BridgeError("无法进入 raw REPL: %s" % exc.message)
        self.in_raw = True
        if soft_reset:
            self.soft_reset()

    def soft_reset(self, timeout=10.0):
        if not self.in_raw:
            self.enter_raw(soft_reset=False)
        self.write(b"\x01")
        self.read_until(b"raw REPL; CTRL-B to exit\r\n>", timeout=timeout)
        self.write(b"\x04")
        self.read_until(b"soft reboot\r\n", timeout=timeout)
        self.read_until(b"raw REPL; CTRL-B to exit\r\n>", timeout=timeout)

    def exit_raw(self, timeout=3.0):
        if not self.in_raw:
            return b""
        self.write(b"\x02")
        data = self.read_until(b">>> ", timeout=timeout)
        self.in_raw = False
        return data

    def recover_raw(self, timeout=4.0):
        try:
            self.write(b"\x03")
            time.sleep(0.05)
            self.drain(0.05)
            self.write(b"\r\x01")
            self.read_until(b"raw REPL; CTRL-B to exit\r\n>", timeout=timeout)
            self.in_raw = True
            return True
        except Exception:
            self.in_raw = False
            return False

    def exec_raw(self, code, timeout=15.0):
        if not self.in_raw:
            raise BridgeError("尚未进入 raw REPL")
        if isinstance(code, str):
            code = code.encode("utf-8")
        if not code:
            raise BridgeError("空命令会触发软复位，已拒绝")
        try:
            for i in range(0, len(code), 256):
                self.write(code[i : i + 256])
                if i + 256 < len(code):
                    time.sleep(0.01)
            self.write(b"\x04")
            ok = self.read_exact(2, timeout=min(timeout, 5.0))
            if ok != b"OK":
                raise BridgeError("raw REPL 响应异常: %r" % ok)
            out = self.read_until(b"\x04", timeout=timeout)[:-1]
            err = self.read_until(b"\x04", timeout=timeout)[:-1]
            prompt = self.read_exact(1, timeout=timeout)
            if prompt != b">":
                raise BridgeError("raw REPL 提示符失步: %r" % prompt)
            return out, err
        except BridgeError:
            self.recover_raw()
            raise

    def exec_text(self, code, timeout=15.0):
        out, err = self.exec_raw(code, timeout=timeout)
        if err:
            raise _error_from_stderr(err, out)
        return out

    def run_script(self, source, timeout=30.0):
        if isinstance(source, str):
            source = source.encode("utf-8")
        if len(source) > REPL_SRC_MAX:
            raise BridgeError(
                "脚本源码 %d 字节，超过设备 raw REPL 上限 %d 字节"
                % (len(source), REPL_SRC_MAX)
            )
        if not source:
            raise BridgeError("脚本为空")
        out, err = self.exec_raw(source, timeout=timeout)
        return out, err

    def eval_repr(self, expr, timeout=15.0):
        out = self.exec_text("import os\nprint(repr(%s))" % expr, timeout=timeout)
        text = out.decode("utf-8", "replace").replace("\r", "").strip()
        lines = [line for line in text.split("\n") if line.strip()]
        if not lines:
            raise BridgeError("设备未返回表达式结果")
        try:
            return ast.literal_eval(lines[-1])
        except Exception as exc:
            raise BridgeError("无法解析设备返回值 %r: %s" % (lines[-1], exc))

    # --- filesystem operations ---
    def listdir(self, path="/"):
        path = normalize_path(path)
        code = (
            "import os\n"
            "for __mpy_e in os.ilistdir(%s):\n"
            " print(repr(__mpy_e))" % py_quote(path)
        )
        out = self.exec_text(code)
        entries = []
        for line in out.decode("utf-8", "replace").replace("\r", "").split("\n"):
            line = line.strip()
            if not line:
                continue
            try:
                item = ast.literal_eval(line)
            except Exception:
                raise BridgeError("无法解析目录项 %r" % line)
            if not isinstance(item, (tuple, list)) or len(item) < 2:
                raise BridgeError("目录项格式无效: %r" % (item,))
            name = str(item[0])
            mode = int(item[1])
            size = int(item[3]) if len(item) > 3 else 0
            is_dir = (mode & 0x4000) != 0
            entries.append(
                {
                    "name": name,
                    "type": "dir" if is_dir else "file",
                    "size": 0 if is_dir else size,
                    "path": join_remote(path, name),
                }
            )
        entries.sort(
            key=lambda e: (0 if e["type"] == "dir" else 1, e["name"].lower())
        )
        return entries

    def stat(self, path):
        path = normalize_path(path)
        st = self.eval_repr("tuple(os.stat(%s))" % py_quote(path))
        mode = int(st[0])
        size = int(st[6])
        return {
            "type": "dir" if (mode & 0x4000) else "file",
            "size": 0 if (mode & 0x4000) else size,
            "mode": mode,
        }

    def statvfs(self, path="/"):
        path = normalize_path(path)
        st = self.eval_repr("tuple(os.statvfs(%s))" % py_quote(path))
        return {
            "blockSize": int(st[0]),
            "totalBlocks": int(st[2]),
            "freeBlocks": int(st[3]),
            "totalSlots": int(st[5]),
            "freeSlots": int(st[6]),
            "maxName": int(st[9]),
        }

    def mkdir(self, path):
        path = normalize_path(path)
        self.exec_text("import os\nos.mkdir(%s)" % py_quote(path))

    def rmdir(self, path):
        path = normalize_path(path)
        self.exec_text("import os\nos.rmdir(%s)" % py_quote(path))

    def remove(self, path):
        path = normalize_path(path)
        self.exec_text("import os\nos.remove(%s)" % py_quote(path))

    def rename(self, old, new):
        old = normalize_path(old)
        new = normalize_path(new)
        self.exec_text(
            "import os\nos.rename(%s, %s)" % (py_quote(old), py_quote(new))
        )

    def exists(self, path):
        try:
            self.stat(path)
            return True
        except BridgeError as exc:
            if exc.errno == errno_mod.ENOENT:
                return False
            raise

    def ensure_parents(self, path):
        path = normalize_path(path)
        parent = posixpath.dirname(path)
        if parent in ("", "/"):
            return
        current = ""
        for part in parent.strip("/").split("/"):
            if not part:
                continue
            current += "/" + part
            try:
                self.mkdir(current)
            except BridgeError as exc:
                if exc.errno != errno_mod.EEXIST:
                    raise
                st = self.stat(current)
                if st["type"] != "dir":
                    raise BridgeError(
                        "父路径不是目录: %s" % current, errno_mod.ENOTDIR, "ENOTDIR"
                    )

    def read_file(self, path, chunk_size=512):
        path = normalize_path(path)
        q = py_quote(path)
        opened = False
        chunks = []
        try:
            self.exec_text(
                "__mpy_f=open(%s,'rb')\n__mpy_r=__mpy_f.read" % q
            )
            opened = True
            while True:
                out = self.exec_text(
                    "print(__mpy_r(%d).hex())" % int(chunk_size)
                )
                line = out.decode("ascii", "replace").strip()
                if not line:
                    break
                try:
                    chunks.append(bytes.fromhex(line))
                except ValueError:
                    raise BridgeError("读取文件返回了无效数据块: %r" % line[:80])
        finally:
            if opened:
                try:
                    self.exec_text("__mpy_f.close()")
                except Exception:
                    pass
        return b"".join(chunks)

    def _alloc_temp(self, prefix):
        for _ in range(64):
            name = prefix + ("%04x" % random.randrange(0x10000))
            try:
                self.stat(name)
            except BridgeError as exc:
                if exc.errno == errno_mod.ENOENT:
                    return name
                raise
        raise BridgeError("无法分配临时文件名", errno_mod.EEXIST, "EEXIST")

    def write_file(
        self,
        path,
        data,
        verify=True,
        parents=True,
        chunk_size=DEFAULT_CHUNK,
        direct=False,
    ):
        if isinstance(data, str):
            data = data.encode("utf-8")
        data = bytes(data)
        path = normalize_path(path)
        if path == "/":
            raise BridgeError("目标是根目录", errno_mod.EISDIR, "EISDIR")
        if len(data) > 65535:
            raise BridgeError("文件超过 65535 字节", errno_mod.EFBIG, "EFBIG")
        chunk_size = max(256, min(1024, int(chunk_size or DEFAULT_CHUNK)))
        if parents:
            self.ensure_parents(path)

        try:
            target_stat = self.stat(path)
        except BridgeError as exc:
            if exc.errno == errno_mod.ENOENT:
                target_stat = None
            else:
                raise
        if target_stat is not None and target_stat["type"] == "dir":
            raise BridgeError("目标是目录: %s" % path, errno_mod.EISDIR, "EISDIR")

        if direct:
            self._write_direct(path, data, chunk_size)
            if verify:
                check = self.read_file(path, chunk_size=chunk_size)
                if check != data:
                    raise BridgeError(
                        "直接写入校验失败: 目标 %d 字节，读回 %d 字节"
                        % (len(data), len(check))
                    )
            return {"size": len(data), "warning": None, "strategy": "direct"}

        temp = self._alloc_temp("/.~t")
        temp_cleanup = True
        opened = False
        warning = None
        try:
            self.exec_text(
                "__mpy_f=open(%s,'xb')\n__mpy_w=__mpy_f.write"
                % py_quote(temp)
            )
            opened = True
            self._write_chunks(data, chunk_size)
            self.exec_text("__mpy_f.close()")
            opened = False

            if verify:
                check = self.read_file(temp, chunk_size=chunk_size)
                if check != data:
                    raise BridgeError(
                        "写入校验失败: 目标 %d 字节，读回 %d 字节"
                        % (len(data), len(check))
                    )

            if target_stat is None:
                self.rename(temp, path)
                temp_cleanup = False
            else:
                backup = self._alloc_temp("/.~b")
                self.rename(path, backup)
                try:
                    self.rename(temp, path)
                    temp_cleanup = False
                except Exception as exc:
                    try:
                        self.rename(backup, path)
                    except Exception:
                        raise BridgeError(
                            "保存失败且恢复原文件失败: %s（原文件备份在 %s）"
                            % (exc, backup)
                        )
                    raise exc
                try:
                    self.remove(backup)
                except BridgeError as exc:
                    warning = "文件已保存，但删除备份 %s 失败: %s" % (
                        backup,
                        exc.message,
                    )
            return {
                "size": len(data),
                "warning": warning,
                "strategy": "safe",
            }
        finally:
            if opened:
                try:
                    self.exec_text("__mpy_f.close()")
                except Exception:
                    pass
            if temp_cleanup:
                try:
                    self.remove(temp)
                except Exception:
                    pass

    def _write_chunks(self, data, chunk_size):
        for off in range(0, len(data), chunk_size):
            chunk = data[off : off + chunk_size]
            out = self.exec_text("print(__mpy_w(%s))" % bytes_literal(chunk))
            got = out.decode("ascii", "replace").strip()
            if got != str(len(chunk)):
                raise BridgeError(
                    "写入长度不符: 期望 %d，设备返回 %r" % (len(chunk), got)
                )

    def _write_direct(self, path, data, chunk_size):
        opened = False
        try:
            self.exec_text(
                "__mpy_f=open(%s,'wb')\n__mpy_w=__mpy_f.write"
                % py_quote(path)
            )
            opened = True
            self._write_chunks(data, chunk_size)
            self.exec_text("__mpy_f.close()")
            opened = False
        finally:
            if opened:
                try:
                    self.exec_text("__mpy_f.close()")
                except Exception:
                    pass


# ---------------------------------------------------------------------------
# JSON-lines daemon
# ---------------------------------------------------------------------------


class BridgeDaemon:
    def __init__(self, out_stream):
        self.out = out_stream
        self.out_lock = threading.Lock()
        self.transport = None
        self.raw = None
        self.port = None
        self.baud = 115200
        self.repl_active = False
        self.repl_thread = None

    def emit(self, obj):
        line = (json.dumps(obj, ensure_ascii=True) + "\n").encode("ascii")
        with self.out_lock:
            self.out.write(line)
            self.out.flush()

    def _require_raw(self):
        if self.raw is None or not self.raw.in_raw:
            raise BridgeError("设备未连接")
        return self.raw

    def _reject_if_repl(self):
        if self.repl_active:
            raise BridgeError("REPL 终端正打开，请先关闭终端后再操作文件")

    def _stop_repl_thread(self):
        self.repl_active = False
        thread = self.repl_thread
        self.repl_thread = None
        if thread is not None:
            thread.join(timeout=2.0)

    def _repl_reader(self, transport):
        while self.repl_active:
            try:
                data = transport.read(4096, 0.05)
            except Exception as exc:
                if self.repl_active:
                    self.emit(
                        {"event": "replError", "message": str(exc)}
                    )
                self.repl_active = False
                return
            if data:
                self.emit(
                    {
                        "event": "replData",
                        "data": base64.b64encode(data).decode("ascii"),
                    }
                )

    def cmd_ping(self, args):
        return {"version": VERSION, "python": sys.version.split()[0]}

    def cmd_ports(self, args):
        return {"ports": list_ports()}

    def cmd_connect(self, args):
        self.cmd_disconnect({})
        port = str(args.get("port") or "").strip()
        if not port:
            raise BridgeError("未指定串口")
        baud = int(args.get("baud") or 115200)
        transport = None
        raw = None
        try:
            pipe_cmd = os.environ.get("STC_MPY_TEST_PIPE_CMD")
            if pipe_cmd:
                import shlex

                transport = PipeTransport(
                    shlex.split(pipe_cmd, posix=(os.name != "nt"))
                )
            else:
                transport = SerialTransport(port, baud)
            raw = RawRepl(transport)
            raw.enter_raw(soft_reset=bool(args.get("softReset")))
        except Exception:
            if transport is not None:
                try:
                    transport.close()
                except Exception:
                    pass
            raise
        self.transport = transport
        self.raw = raw
        self.port = port
        self.baud = baud
        result = {"port": port, "baud": baud, "fs": None, "fsError": None}
        try:
            result["fs"] = raw.statvfs("/")
        except BridgeError as exc:
            result["fsError"] = exc.message
        return result

    def cmd_disconnect(self, args):
        self._stop_repl_thread()
        if self.raw is not None and self.raw.in_raw:
            try:
                self.raw.exit_raw(timeout=1.0)
                time.sleep(0.05)
            except Exception:
                pass
        if self.transport is not None:
            try:
                self.transport.close()
            except Exception:
                pass
        self.transport = None
        self.raw = None
        self.port = None
        return None

    def cmd_listdir(self, args):
        self._reject_if_repl()
        raw = self._require_raw()
        return {"entries": raw.listdir(args.get("path") or "/")}

    def cmd_stat(self, args):
        self._reject_if_repl()
        raw = self._require_raw()
        return raw.stat(args.get("path") or "/")

    def cmd_statvfs(self, args):
        self._reject_if_repl()
        raw = self._require_raw()
        return raw.statvfs(args.get("path") or "/")

    def cmd_readfile(self, args):
        self._reject_if_repl()
        raw = self._require_raw()
        data = raw.read_file(
            args.get("path") or "/",
            chunk_size=args.get("chunkSize") or DEFAULT_CHUNK,
        )
        return {
            "data": base64.b64encode(data).decode("ascii"),
            "size": len(data),
        }

    def cmd_writefile(self, args):
        self._reject_if_repl()
        raw = self._require_raw()
        try:
            data = base64.b64decode(args.get("data") or "", validate=True)
        except Exception:
            raise BridgeError("请求中的文件数据不是有效 base64")
        result = raw.write_file(
            args.get("path") or "/",
            data,
            verify=bool(args.get("verify", True)),
            parents=bool(args.get("parents", True)),
            chunk_size=args.get("chunkSize") or DEFAULT_CHUNK,
            direct=bool(args.get("direct", False)),
        )
        result["size"] = len(data)
        return result

    def cmd_mkdir(self, args):
        self._reject_if_repl()
        self._require_raw().mkdir(args.get("path") or "/")
        return None

    def cmd_rmdir(self, args):
        self._reject_if_repl()
        self._require_raw().rmdir(args.get("path") or "/")
        return None

    def cmd_remove(self, args):
        self._reject_if_repl()
        self._require_raw().remove(args.get("path") or "/")
        return None

    def cmd_rename(self, args):
        self._reject_if_repl()
        self._require_raw().rename(
            args.get("old") or "", args.get("new") or ""
        )
        return None

    def cmd_run(self, args):
        self._reject_if_repl()
        raw = self._require_raw()
        source_b64 = args.get("source")
        if source_b64 is not None:
            source = base64.b64decode(source_b64)
        else:
            source = str(args.get("text") or "").encode("utf-8")
        timeout = float(args.get("timeout") or 30.0)
        out, err = raw.run_script(source, timeout=timeout)
        return {
            "ok": not bool(err),
            "stdout": base64.b64encode(out).decode("ascii"),
            "stderr": base64.b64encode(err).decode("ascii"),
        }

    def cmd_info(self, args):
        self._reject_if_repl()
        raw = self._require_raw()
        info = {"port": self.port, "baud": self.baud}
        try:
            out = raw.exec_text(
                "import sys\nprint(sys.platform)\nprint(sys.version)"
            )
            lines = out.decode("utf-8", "replace").replace("\r", "").splitlines()
            if len(lines) >= 1:
                info["platform"] = lines[0].strip()
            if len(lines) >= 2:
                info["version"] = lines[1].strip()
        except BridgeError:
            pass
        try:
            out = raw.exec_text("import gc\nprint(gc.mem_free())")
            info["memFree"] = int(out.decode("ascii", "replace").strip())
        except Exception:
            pass
        try:
            info["fs"] = raw.statvfs("/")
        except BridgeError as exc:
            info["fsError"] = exc.message
        return info

    def cmd_repl_open(self, args):
        raw = self._require_raw()
        if self.repl_active:
            raise BridgeError("REPL 已打开")
        initial = b""
        if raw.in_raw:
            initial = raw.exit_raw(timeout=3.0)
        if raw._buf:
            initial += bytes(raw._buf)
            raw._buf.clear()
        self.repl_active = True
        self.repl_thread = threading.Thread(
            target=self._repl_reader,
            args=(self.transport,),
            name="mpy-repl-reader",
            daemon=True,
        )
        self.repl_thread.start()
        return {"output": base64.b64encode(initial).decode("ascii")}

    def cmd_repl_input(self, args):
        if not self.repl_active:
            raise BridgeError("REPL 未打开")
        try:
            data = base64.b64decode(args.get("data") or "", validate=True)
        except Exception:
            raise BridgeError("无效的输入数据")
        self.transport.write(data)
        return None

    def cmd_repl_close(self, args):
        if self.repl_active:
            self._stop_repl_thread()
            try:
                self.raw.enter_raw(soft_reset=False)
            except Exception as exc:
                raise BridgeError("关闭 REPL 后重新进入 raw 失败: %s" % exc)
        return None

    def cmd_reset(self, args):
        if self.repl_active:
            raise BridgeError("请先关闭 REPL 终端")
        raw = self._require_raw()
        if not args.get("hard"):
            raw.soft_reset()
            return None
        port = self.port
        baud = self.baud
        # Send machine.reset() through raw REPL and wait for USB re-enumeration.
        try:
            raw.write(b"import machine\nmachine.reset()\x04")
        except Exception:
            pass
        time.sleep(0.25)
        try:
            self.transport.close()
        except Exception:
            pass
        self.transport = None
        self.raw = None
        deadline = time.monotonic() + 12.0
        last_error = None
        while time.monotonic() < deadline:
            transport = None
            try:
                transport = SerialTransport(port, baud)
                new_raw = RawRepl(transport)
                new_raw.enter_raw(soft_reset=False, timeout=3.0)
                self.transport = transport
                self.raw = new_raw
                return None
            except Exception as exc:
                last_error = exc
                if transport is not None:
                    try:
                        transport.close()
                    except Exception:
                        pass
                time.sleep(0.15)
        raise BridgeError("硬件复位后重新连接失败: %s" % last_error)

    def handle_request(self, request):
        request_id = request.get("id")
        cmd = request.get("cmd")
        args = request.get("args") or {}
        handler = getattr(self, "cmd_" + str(cmd), None)
        if handler is None:
            return {
                "id": request_id,
                "ok": False,
                "error": {"message": "未知命令: %r" % (cmd,)},
            }
        try:
            result = handler(args)
            if result is None:
                result = {}
            return {"id": request_id, "ok": True, "result": result}
        except BridgeError as exc:
            err = {"message": exc.message}
            if exc.errno is not None:
                err["errno"] = exc.errno
            if exc.code:
                err["code"] = exc.code
            if exc.stdout:
                err["stdout"] = base64.b64encode(exc.stdout).decode("ascii")
            return {"id": request_id, "ok": False, "error": err}
        except Exception as exc:
            return {
                "id": request_id,
                "ok": False,
                "error": {"message": "%s: %s" % (type(exc).__name__, exc)},
            }

    def serve(self, in_stream):
        for raw_line in in_stream:
            line = raw_line.strip()
            if not line:
                continue
            try:
                request = json.loads(line.decode("utf-8"))
            except Exception as exc:
                self.emit(
                    {
                        "id": None,
                        "ok": False,
                        "error": {"message": "无效 JSON: %s" % exc},
                    }
                )
                continue
            if request.get("cmd") == "exit":
                self.cmd_disconnect({})
                self.emit({"id": request.get("id"), "ok": True, "result": {}})
                return 0
            response = self.handle_request(request)
            self.emit(response)
        self.cmd_disconnect({})
        return 0


def main(argv):
    if len(argv) >= 2 and argv[1] == "ports":
        sys.stdout.write(json.dumps(list_ports()) + "\n")
        return 0
    if len(argv) >= 2 and argv[1] == "serve":
        daemon = BridgeDaemon(sys.stdout.buffer)
        return daemon.serve(sys.stdin.buffer)
    sys.stderr.write(
        "usage: mpy_bridge.py serve | ports\n"
    )
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))