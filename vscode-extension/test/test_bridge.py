#!/usr/bin/env python3
"""Bridge protocol / VFS tests against the repository host simulator."""
import base64
import os
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "vscode-extension", "py"))
import mpy_bridge  # noqa: E402


class PipeTransport:
    def __init__(self, argv):
        self.proc = subprocess.Popen(
            argv,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            bufsize=0,
        )
        self._cond = threading.Condition()
        self._buf = bytearray()
        self._eof = False
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

    def _read_loop(self):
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
        view = memoryview(data)
        while view:
            n = os.write(self.proc.stdin.fileno(), view)
            view = view[n:]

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
            self.proc.terminate()
            try:
                self.proc.wait(timeout=2)
            except Exception:
                self.proc.kill()
        try:
            self.proc.stdout.close()
        except Exception:
            pass


def expect_error(fn, errno=None, fragment=None):
    try:
        fn()
    except mpy_bridge.BridgeError as exc:
        if errno is not None and exc.errno != errno:
            raise AssertionError(
                "expected errno %s, got %s (%s)" % (errno, exc.errno, exc.message)
            )
        if fragment is not None and fragment not in exc.message:
            raise AssertionError(
                "expected %r in error, got %r" % (fragment, exc.message)
            )
        return exc
    raise AssertionError("expected BridgeError")


def test_common(host, label):
    t = PipeTransport([host])
    raw = mpy_bridge.RawRepl(t)
    try:
        raw.enter_raw(soft_reset=True)
        assert raw.in_raw
        assert raw.listdir("/") == [], raw.listdir("/")
        fs = raw.statvfs("/")
        assert fs["blockSize"] in (512, 4096), fs
        assert fs["maxName"] == 23, fs

        # Basic text, empty file, binary, overwrite, directories, UTF-8 names.
        raw.write_file("/a.txt", b"hello\n")
        assert raw.read_file("/a.txt") == b"hello\n"
        assert raw.stat("/a.txt")["size"] == 6
        raw.write_file("/empty.bin", b"")
        assert raw.read_file("/empty.bin") == b""
        payload = bytes((i * 73 + 19) & 0xFF for i in range(2300)) + b"\x00\x04\x18\r\n'\"\\\xff"
        raw.write_file("/blob.bin", payload, chunk_size=512)
        assert raw.read_file("/blob.bin", chunk_size=512) == payload
        raw.write_file("/blob.bin", b"short")
        assert raw.read_file("/blob.bin") == b"short"
        raw.remove("/a.txt")
        raw.remove("/empty.bin")
        raw.remove("/blob.bin")
        raw.mkdir("/src")
        raw.write_file("/src/nested.py", "print('你好')\n".encode("utf-8"))
        assert raw.read_file("/src/nested.py").decode() == "print('你好')\n"
        utf8_name = "/src/中文'1.py"
        raw.write_file(utf8_name, b"x = 1\n")
        names = {e["name"]: e for e in raw.listdir("/src")}
        assert "中文'1.py" in names and names["中文'1.py"]["type"] == "file"
        assert "nested.py" in names
        expect_error(lambda: raw.stat("/missing"), errno=2)
        expect_error(lambda: raw.read_file("/missing"), errno=2)

        # Rename / delete.
        raw.rename("/src/nested.py", "/src/renamed.py")
        assert raw.exists("/src/renamed.py") and not raw.exists("/src/nested.py")
        raw.remove("/src/renamed.py")
        raw.remove(utf8_name)
        raw.rmdir("/src")
        assert raw.listdir("/") == []

        # Path validation / reserved temp cleanup.
        long_path = "/" + "a" * 24
        expect_error(lambda: raw.write_file(long_path, b"x"), errno=36)
        raw.write_file("/keep.txt", b"keep")
        assert all(not e["name"].startswith(".~") for e in raw.listdir("/"))

        # Script execution and error frames.
        out, err = raw.run_script("print(6*7)\n")
        assert out.strip() == b"42" and not err
        out, err = raw.run_script("a=[]\na[0]=1\n")
        assert b"IndexError" in err, err
        expect_error(lambda: raw.run_script("x" * 9000), fragment="超过")

        # Soft reset keeps data and rejects invalid / handles re-entry.
        raw.soft_reset()
        assert raw.read_file("/keep.txt") == b"keep"
        raw.exit_raw()
        assert not raw.in_raw
        raw.enter_raw(soft_reset=False)
        assert raw.read_file("/keep.txt") == b"keep"

        # Large file up to backend-specific capacity (internal max 15.5 KiB).
        if fs["blockSize"] == 512:
            raw.remove("/keep.txt")
            big = bytes((i * 31 + 7) & 0xFF for i in range(15872))
            raw.write_file("/big.bin", big, chunk_size=1024)
            assert raw.read_file("/big.bin", chunk_size=1024) == big
            # Safe overwrite would need a second 15.5 KiB copy; it must fail
            # without changing the original, then direct mode can replace it.
            replacement = bytes((i * 13 + 1) & 0xFF for i in range(15872))
            expect_error(
                lambda: raw.write_file("/big.bin", replacement, chunk_size=1024),
                errno=28,
            )
            assert raw.read_file("/big.bin", chunk_size=1024) == big
            raw.write_file("/big.bin", replacement, chunk_size=1024, direct=True)
            assert raw.read_file("/big.bin", chunk_size=1024) == replacement
            expect_error(
                lambda: raw.write_file("/too.big", b"x" * 15873), errno=28
            )
            raw.remove("/big.bin")
        else:
            big = bytes((i * 17 + 3) & 0xFF for i in range(5000))
            raw.write_file("/big.bin", big, chunk_size=1024)
            assert raw.read_file("/big.bin", chunk_size=1024) == big
            raw.remove("/big.bin")
        if raw.exists("/keep.txt"):
            raw.remove("/keep.txt")
        assert raw.listdir("/") == []
        print("[ OK ] %s" % label)
    finally:
        try:
            raw.close if hasattr(raw, "close") else None
        except Exception:
            pass
        try:
            t.close()
        except Exception:
            pass


def test_daemon_json():
    """Exercise the JSON-lines wrapper with a lightweight fake REPL."""
    import io

    class FakeRaw:
        in_raw = True
        _buf = b""

        def listdir(self, path="/"):
            return [{"name": "a.py", "type": "file", "size": 3, "path": "/a.py"}]

        def statvfs(self, path="/"):
            return {"blockSize": 512, "totalBlocks": 16, "freeBlocks": 15,
                    "totalSlots": 16, "freeSlots": 15, "maxName": 23}

        def write_file(self, path, data, verify=True, parents=True, chunk_size=512, direct=False):
            return {"size": len(data), "warning": None, "strategy": "direct" if direct else "safe"}

    out = io.BytesIO()
    daemon = mpy_bridge.BridgeDaemon(out)
    daemon.raw = FakeRaw()
    daemon.port = "COM8"
    responses = []
    for req in (
        {"id": 1, "cmd": "ping"},
        {"id": 2, "cmd": "ports"},
        {"id": 3, "cmd": "listdir", "args": {"path": "/"}},
        {"id": 4, "cmd": "writefile", "args": {"path": "/a.py", "data": base64.b64encode(b"abc").decode()}},
        {"id": 5, "cmd": "unknown"},
    ):
        responses.append(daemon.handle_request(req))
    assert responses[0]["ok"] and "version" in responses[0]["result"]
    assert responses[2]["result"]["entries"][0]["name"] == "a.py"
    assert responses[3]["result"]["size"] == 3
    assert not responses[4]["ok"]
    print("[ OK ] daemon_json")


def main():
    host_dir = os.path.join(ROOT, "host")
    suffix = ".exe" if os.name == "nt" else ""
    pairs = [
        (os.environ.get("MPY_HOST", os.path.join(host_dir, "mpy_host" + suffix)), "internal_raw_repl_vfs"),
        (os.environ.get("MPY_HOST_W25", os.path.join(host_dir, "mpy_host_w25" + suffix)), "w25q_raw_repl_vfs"),
    ]
    failures = 0
    for host, label in pairs:
        if not os.path.exists(host):
            print("[SKIP] %s: missing %s" % (label, host))
            continue
        try:
            test_common(host, label)
        except Exception as exc:
            failures += 1
            import traceback
            traceback.print_exc()
            print("[FAIL] %s: %s" % (label, exc))
    try:
        test_daemon_json()
    except Exception as exc:
        failures += 1
        import traceback
        traceback.print_exc()
        print("[FAIL] daemon_json: %s" % exc)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())