#!/usr/bin/env python3
"""Host-side regression tests for the STC32G MicroPython-compatible firmware."""
import os
import subprocess
import sys
import threading
import time

if os.name == "posix":
    import pty
    import select
    import termios
    import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TEST_DIR = os.path.join(ROOT, "tests", "py")


def resolve_host_bin():
    env_host = os.environ.get("MPY_HOST")
    if env_host:
        return env_host
    name = "mpy_host.exe" if os.name == "nt" else "mpy_host"
    return os.path.join(ROOT, "host", name)


HOST_BIN = resolve_host_bin()

failures = []


def fail(name, detail):
    failures.append(name)
    print(f"[FAIL] {name}: {detail}")


def ok(name):
    print(f"[ OK ] {name}")


def normalize(data):
    return data.replace("\r\n", "\n").replace("\r", "\n").rstrip("\n")


def run_script(name, expect_ok=True):
    script = os.path.join(TEST_DIR, name + ".py")
    expected_path = os.path.join(TEST_DIR, name + ".expected")
    proc = subprocess.run(
        [HOST_BIN, script], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        timeout=20,
    )
    out = proc.stdout.decode("utf-8", "replace")
    err = proc.stderr.decode("utf-8", "replace")
    if expect_ok:
        if proc.returncode != 0:
            fail(name, f"exit={proc.returncode} stderr={err!r} stdout={out!r}")
            return
        expected = open(expected_path, "r", encoding="utf-8").read()
        if normalize(out) != normalize(expected):
            fail(name, "output mismatch\n--- got ---\n%s\n--- expected ---\n%s" %
                 (normalize(out), normalize(expected)))
        else:
            ok(name)
    else:
        if proc.returncode == 0:
            fail(name, "expected non-zero exit")
        elif not err.strip():
            fail(name, "expected error output on stderr")
        else:
            ok(name)


def run_inline(src, expected_fragment):
    proc = subprocess.run(
        [HOST_BIN, "-c", src], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        timeout=10,
    )
    out = proc.stdout.decode("utf-8", "replace")
    err = proc.stderr.decode("utf-8", "replace")
    if proc.returncode != 0 or expected_fragment not in out:
        fail("inline:" + src, f"rc={proc.returncode} out={out!r} err={err!r}")


class PipeReader:
    """Background reader for a subprocess pipe with timeout-aware reads."""

    def __init__(self, stream):
        self._cond = threading.Condition()
        self._buf = bytearray()
        self._eof = False
        self._thread = threading.Thread(
            target=self._run, args=(stream.fileno(),), daemon=True)
        self._thread.start()

    def _run(self, fd):
        try:
            while True:
                try:
                    chunk = os.read(fd, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                with self._cond:
                    self._buf.extend(chunk)
                    self._cond.notify_all()
        finally:
            with self._cond:
                self._eof = True
                self._cond.notify_all()

    def read_until(self, needle, timeout=3.0):
        end = time.monotonic() + timeout
        with self._cond:
            while True:
                idx = self._buf.find(needle)
                if idx != -1:
                    end_idx = idx + len(needle)
                    got = bytes(self._buf[:end_idx])
                    del self._buf[:end_idx]
                    return got
                if self._eof:
                    raise TimeoutError(
                        f"EOF waiting {needle!r}, got {bytes(self._buf)!r}")
                remain = end - time.monotonic()
                if remain <= 0:
                    raise TimeoutError(
                        f"timeout waiting {needle!r}, got {bytes(self._buf)!r}")
                self._cond.wait(remain)


if os.name == "posix":
    class PtyRepl:
        def __init__(self):
            self.master, self.slave = pty.openpty()
            tty.setraw(self.slave)
            self.proc = subprocess.Popen(
                [HOST_BIN], stdin=self.slave, stdout=self.slave,
                stderr=self.slave, close_fds=True,
                env=dict(os.environ, PYTHONUNBUFFERED="1"),
            )
            os.close(self.slave)
            self.buf = b""

        def read_until(self, needle, timeout=3.0):
            end = time.time() + timeout
            while needle not in self.buf:
                remain = end - time.time()
                if remain <= 0:
                    raise TimeoutError(
                        f"timeout waiting {needle!r}, got {self.buf!r}")
                r, _, _ = select.select([self.master], [], [], remain)
                if not r:
                    continue
                try:
                    chunk = os.read(self.master, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                self.buf += chunk
            if needle not in self.buf:
                raise TimeoutError(f"EOF waiting {needle!r}, got {self.buf!r}")
            idx = self.buf.index(needle) + len(needle)
            got, self.buf = self.buf[:idx], self.buf[idx:]
            return got

        def send(self, data):
            os.write(self.master, data)

        def close(self):
            try:
                self.proc.terminate()
                self.proc.wait(timeout=2)
            except Exception:
                try:
                    self.proc.kill()
                except Exception:
                    pass
            try:
                os.close(self.master)
            except Exception:
                pass


    def open_repl():
        return PtyRepl()
else:
    class WinPipeRepl:
        def __init__(self):
            self.proc = subprocess.Popen(
                [HOST_BIN], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                env=dict(os.environ, PYTHONUNBUFFERED="1"),
            )
            self.reader = PipeReader(self.proc.stdout)

        def read_until(self, needle, timeout=3.0):
            return self.reader.read_until(needle, timeout)

        def send(self, data):
            if self.proc.stdin is None:
                return
            try:
                self.proc.stdin.write(data)
                self.proc.stdin.flush()
            except (BrokenPipeError, OSError):
                pass

        def close(self):
            try:
                self.proc.terminate()
                self.proc.wait(timeout=2)
            except Exception:
                try:
                    self.proc.kill()
                except Exception:
                    pass
            for stream in (self.proc.stdin, self.proc.stdout):
                if stream is not None:
                    try:
                        stream.close()
                    except Exception:
                        pass


    def open_repl():
        return WinPipeRepl()


def probe_raw_paste(r):
    """Enter raw-paste mode and return the advertised window size."""
    r.send(b"\x05A\x01")
    got = r.read_until(b"R\x01", timeout=3)
    if b"R\x01" not in got:
        raise AssertionError(got)
    header = r.read_until(b"\x01", timeout=3)
    if len(header) != 3:
        raise AssertionError(header)
    window = header[0] | (header[1] << 8)
    if window == 0:
        raise AssertionError(header)
    return window


def test_repl_protocol():
    r = open_repl()
    try:
        r.send(b'print("friendly ok")\r')
        r.read_until(b"friendly ok\r\n", timeout=5)
        r.read_until(b">>> ", timeout=5)

        r.send(b"\x01")
        r.read_until(b"raw REPL; CTRL-B to exit\r\n>", timeout=3)

        r.send(b"\x04")
        r.read_until(b"soft reboot\r\n", timeout=3)
        r.read_until(b"raw REPL; CTRL-B to exit\r\n", timeout=3)
        r.read_until(b">", timeout=3)

        r.send(b'print("raw ok")\x04')
        r.read_until(b"OK", timeout=3)
        r.read_until(b"raw ok\r\n", timeout=3)
        r.read_until(b"\x04", timeout=3)
        r.read_until(b"\x04", timeout=3)
        r.read_until(b">", timeout=3)

        # raw-paste capability probe: device enters flow-controlled paste mode
        r.send(b"\x05A\x01")
        got = r.read_until(b"R\x01", timeout=3)
        if b"R\x01" not in got:
            raise AssertionError(got)
        # 16-bit LE window increment (128) + initial flow-control token
        got = r.read_until(b"\x01", timeout=3)
        if got != b"\x80\x00\x01":
            raise AssertionError(got)

        r.send(b'print("paste ok")\x04')
        r.read_until(b"\x04", timeout=3)       # end-of-data ack
        got = r.read_until(b"\x04", timeout=3)  # stdout terminator
        if b"paste ok\r\n" not in got:
            raise AssertionError(got)
        r.read_until(b"\x04", timeout=3)       # stderr terminator
        r.read_until(b">", timeout=3)          # raw prompt

        # raw-paste spanning several flow-control windows
        window = probe_raw_paste(r)
        target_len = min(8000, max(300, window * 2 + 44))
        tail = b"\r\nprint('paste multi ok')\r\nprint(6 * 7)\r\n"
        payload = b"#" + b"p" * (target_len - 1 - len(tail)) + tail
        if len(payload) != target_len:
            raise AssertionError((len(payload), target_len))
        sent = 0
        while sent < len(payload):
            chunk = payload[sent:sent + window]
            r.send(chunk)
            sent += len(chunk)
            if sent % window == 0:
                token = r.read_until(b"\x01", timeout=3)
                if token != b"\x01":
                    raise AssertionError(token)
        r.send(b"\x04")
        r.read_until(b"\x04", timeout=3)       # end-of-data ack
        got = r.read_until(b"\x04", timeout=3)  # stdout terminator
        if b"paste multi ok\r\n42\r\n" not in got:
            raise AssertionError(got)
        r.read_until(b"\x04", timeout=3)       # stderr terminator
        r.read_until(b">", timeout=3)          # raw prompt

        r.send(b"\x02")
        r.read_until(b">>> ", timeout=3)
        ok("repl_protocol")
    except Exception as e:
        fail("repl_protocol", repr(e))
    finally:
        r.close()


def test_repl_exceptions():
    r = open_repl()
    try:
        r.read_until(b">>> ")
        for source, expected in (
            (b"missing", b"NameError: name 'missing' is not defined"),
            (b"1/0", b"ZeroDivisionError: division by zero"),
            (b'raise ValueError("bad")', b"ValueError: bad"),
            (b"a=[];a[0]=7", b"IndexError: list assignment index out of range"),
            (b"import math;math.fmod(2,0)", b"ValueError: math domain error"),
            (b"print(1.5)", b"1.5"),
        ):
            r.send(source + b"\r")
            got = r.read_until(b">>> ", timeout=5)
            if not got.endswith(b"\r\n" + expected + b"\r\n>>> "):
                raise AssertionError(got)

        # Raw REPL: the stderr section uses the classified exception name.
        r.send(b"\x01")
        r.read_until(b"raw REPL; CTRL-B to exit\r\n>", timeout=3)

        r.send(b"missing\x04")
        got = r.read_until(b"\x04>", timeout=3)
        if (b"OK\x04" not in got or
                b"NameError: name 'missing' is not defined\r\n" not in got):
            raise AssertionError(got)

        r.send(b"1/0\x04")
        got = r.read_until(b"\x04>", timeout=3)
        if b"ZeroDivisionError: division by zero\r\n" not in got:
            raise AssertionError(got)

        r.send(b'raise TypeError("bad")\x04')
        got = r.read_until(b"\x04>", timeout=3)
        if b"TypeError: bad\r\n" not in got:
            raise AssertionError(got)

        # Raw-paste shares the same uncaught-exception reporting path.
        probe_raw_paste(r)
        r.send(b"1/0\x04")
        r.read_until(b"\x04", timeout=3)  # end-of-data ack
        got = r.read_until(b"\x04>", timeout=3)
        if b"ZeroDivisionError: division by zero\r\n" not in got:
            raise AssertionError(got)

        r.send(b"\x02")
        r.read_until(b">>> ", timeout=3)
        ok("repl_exceptions")
    except Exception as e:
        fail("repl_exceptions", repr(e))
    finally:
        r.close()


def main():
    if not os.path.exists(HOST_BIN):
        print(f"host binary not found: {HOST_BIN}", file=sys.stderr)
        sys.exit(2)

    run_script("basic", expect_ok=True)
    run_script("machine_sim", expect_ok=True)
    run_script("advanced", expect_ok=True)
    run_script("fs_extra", expect_ok=True)
    run_script("features", expect_ok=True)
    run_script("features2", expect_ok=True)
    run_script("exceptions", expect_ok=True)
    run_script("del_unpack", expect_ok=True)
    run_script("fs_limits")
    run_script("vfs_modes")
    run_script("vfs_modes_plus")
    run_script("vfs_modes_bin")
    run_script("vfs_ctx")
    run_script("vfs_lines")
    run_script("vfs_seek")
    run_script("vfs_codec")
    run_script("vfs_bytes")
    run_script("vfs_span")
    run_script("vfs_text")
    run_script("vfs_statvfs")
    run_script("vfs_os_dir")
    run_script("vfs_os_stat")
    run_script("vfs_os_rename")
    run_script("vfs_os_remove")
    run_script("vfs_os_errors")
    run_script("vfs_os_bounds")
    run_script("vfs_os_limits")
    run_script("vfs_edges")
    run_script("vfs_memory")
    run_script("time_math")
    run_script("runtime_limits")
    run_script("errors", expect_ok=False)
    run_inline("print(6 * 7)", "42")
    run_inline("print('你好'.encode().hex())", "e4bda0e5a5bd")
    run_inline("import sys; print(sys.platform)", "stc32g144k246")
    test_repl_protocol()
    test_repl_exceptions()

    if failures:
        print(f"\n{len(failures)} test(s) failed: {', '.join(failures)}")
        sys.exit(1)
    print("\nAll host tests passed.")


if __name__ == "__main__":
    main()