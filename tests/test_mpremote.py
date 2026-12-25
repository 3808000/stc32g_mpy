#!/usr/bin/env python3
"""End-to-end mpremote transport tests over the repository host simulator.

The tests import the *real* mpremote SerialTransport class and its inherited
Transport filesystem methods.  Only SerialTransport.__init__ is bypassed: a
small PipeSerial adapter connects the transport's serial byte stream to the
stdin/stdout pipes of host/mpy_host(.exe).  All raw REPL / raw-paste / fs
protocol code exercised here is therefore the released mpremote code.

Run with python tests/test_mpremote.py after building the host simulator.
Install mpremote (tested with 1.29.0 and pyserial 3.5) or supply its package
location via MPREMOTE_PATH. MPY_HOST selects the host simulator.
"""

import argparse
import contextlib
import glob
import io
import os
import subprocess
import sys
import tempfile
import threading
import time
import traceback

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_MPREMOTE_DIR = os.path.join(ROOT, ".scratch", "mpremote_pypi", "extracted")
MPREMOTE_WHEEL_DIR = os.path.join(ROOT, ".scratch", "mpremote_pypi")


def _add_mpremote_paths():
    candidates = []
    env_path = os.environ.get("MPREMOTE_PATH")
    if env_path:
        candidates.extend(p for p in env_path.split(os.pathsep) if p)
    if os.path.isdir(DEFAULT_MPREMOTE_DIR):
        candidates.append(DEFAULT_MPREMOTE_DIR)
    elif os.path.isdir(MPREMOTE_WHEEL_DIR):
        candidates.extend(sorted(glob.glob(os.path.join(MPREMOTE_WHEEL_DIR, "*.whl"))))
    if not candidates:
        candidates.append(MPREMOTE_WHEEL_DIR)
    for path in reversed(candidates):
        if path not in sys.path:
            sys.path.insert(0, path)


_add_mpremote_paths()

try:
    import mpremote
    from mpremote import commands as mpremote_commands
    from mpremote.transport import TransportError
    from mpremote.transport_serial import SerialTransport
except ImportError as exc:
    raise SystemExit(
        "cannot import mpremote/pyserial: {}\n"
        "expected extracted release at {} or set MPREMOTE_PATH".format(
            exc, DEFAULT_MPREMOTE_DIR
        )
    )


# Binary data spanning 6 default 256-byte mpremote chunks, containing all byte
# values plus transport-framing-looking bytes (0x04, 0x18, CR/LF, NUL, 0xff).
PAYLOAD = bytes((i * 73 + 19) & 0xFF for i in range(1300)) + (
    b"\x00\x04\x18\r\n'\"\\\xff\xfe"
)


def resolve_host_bin():
    env_host = os.environ.get("MPY_HOST")
    if env_host:
        return env_host
    name = "mpy_host.exe" if os.name == "nt" else "mpy_host"
    return os.path.join(ROOT, "host", name)


def _remote_name(tag):
    return "mp_{}_{}.bin".format(tag, os.getpid())


class PipeSerial:
    """Pyserial-compatible blocking byte stream backed by a subprocess pipe."""

    def __init__(self, argv, timeout=5.0):
        self.timeout = timeout
        self.dtr = True
        self.rts = True
        self._cond = threading.Condition()
        self._buf = bytearray()
        self._rx_log = bytearray()
        self._tx_log = bytearray()
        self._eof = False
        self._closed = False
        env = dict(os.environ)
        env["PYTHONUNBUFFERED"] = "1"
        self.proc = subprocess.Popen(
            argv,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            bufsize=0,
            env=env,
        )
        self._in_fd = self.proc.stdin.fileno()
        self._out_fd = self.proc.stdout.fileno()
        self._thread = threading.Thread(
            target=self._reader, args=(self._out_fd,), name="mpy-host-reader", daemon=True
        )
        self._thread.start()

    def _reader(self, fd):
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
                    if len(self._rx_log) < (1 << 20):
                        self._rx_log.extend(chunk)
                    self._cond.notify_all()
        finally:
            with self._cond:
                self._eof = True
                self._cond.notify_all()

    @property
    def tx(self):
        with self._cond:
            return bytes(self._tx_log)

    @property
    def rx_tail(self):
        with self._cond:
            return bytes(self._rx_log[-400:])

    def isOpen(self):
        return not self._closed and self.proc.poll() is None

    def write(self, data):
        if isinstance(data, str):
            data = data.encode("utf-8")
        data = bytes(data)
        with self._cond:
            if self._closed:
                raise OSError("pipe is closed")
            self._tx_log.extend(data)
        view = memoryview(data)
        try:
            while view:
                n = os.write(self._in_fd, view)
                if n <= 0:
                    raise OSError("short write to host simulator")
                view = view[n:]
        except OSError:
            raise

    def flush(self):
        pass

    def inWaiting(self):
        with self._cond:
            return len(self._buf)

    def read(self, n=1):
        if n is None or n <= 0:
            return b""
        deadline = None if self.timeout is None else time.monotonic() + self.timeout
        with self._cond:
            while len(self._buf) < n and not self._eof and not self._closed:
                if deadline is None:
                    self._cond.wait()
                else:
                    remain = deadline - time.monotonic()
                    if remain <= 0:
                        break
                    self._cond.wait(remain)
            take = min(n, len(self._buf))
            out = bytes(self._buf[:take])
            del self._buf[:take]
            return out

    def close(self):
        with self._cond:
            if self._closed:
                return
            self._closed = True
            self._eof = True
            self._cond.notify_all()
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        if self.proc.poll() is None:
            try:
                self.proc.terminate()
            except Exception:
                pass
            try:
                self.proc.wait(timeout=2)
            except Exception:
                try:
                    self.proc.kill()
                except Exception:
                    pass
                try:
                    self.proc.wait(timeout=2)
                except Exception:
                    pass
        try:
            self.proc.stdout.close()
        except Exception:
            pass
        self._thread.join(timeout=2)


class HostPipeSerialTransport(SerialTransport):
    """Real mpremote SerialTransport protocol on a host-simulator pipe."""

    def __init__(self, pipe):
        # Same state SerialTransport.__init__ initialises, but with no serial
        # port open and no use of pyserial's OS-specific port discovery.
        self.in_raw_repl = False
        self.use_raw_paste = True
        self.device_name = "pipe:mpy_host"
        self.mounted = False
        self.is_pty = False
        self.serial = pipe


@contextlib.contextmanager
def open_transport(soft_reset=True):
    host_bin = resolve_host_bin()
    if not os.path.exists(host_bin):
        raise AssertionError(
            "host simulator not found: {} (set MPY_HOST or run make host)".format(host_bin)
        )
    pipe = PipeSerial([host_bin])
    transport = HostPipeSerialTransport(pipe)
    try:
        transport.enter_raw_repl(soft_reset=soft_reset)
        yield transport, pipe
    finally:
        try:
            if transport.in_raw_repl:
                transport.exit_raw_repl()
        except Exception:
            pass
        try:
            transport.close()
        except Exception:
            pass
        if pipe.proc.poll() is None:
            pipe.close()


class DummyState:
    """Minimal mpremote command-state object used by commands.do_filesystem."""

    def __init__(self, transport):
        self.transport = transport

    def ensure_raw_repl(self, soft_reset=False):
        if not self.transport.in_raw_repl:
            self.transport.enter_raw_repl(soft_reset=soft_reset)

    def did_action(self):
        pass


def _run_fs(state, command, paths):
    args = argparse.Namespace(
        command=[command],
        path=list(paths),
        recursive=False,
        force=False,  # exercise the default hash check and host-side fallback
        verbose=False,
        size=False,
        human=False,
    )
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        mpremote_commands.do_filesystem(state, args)
    return out.getvalue()


def _remove_if_exists(transport, remote):
    try:
        transport.fs_rmfile(remote)
    except (OSError, TransportError):
        pass


def _check(cond, message):
    if not cond:
        raise AssertionError(message)


def test_transport_and_binary_roundtrip():
    """Upload/download binary data in 256-byte chunks including chunk boundaries."""
    with open_transport() as (transport, pipe):
        out = transport.exec("print(6 * 7)")
        _check(b"42" in out, "basic exec failed, got {!r}".format(out))

        # mpremote 1.29.0 probes raw-paste mode before each command; ensure the
        # probe really reached the simulator.
        _check(
            b"\x05A\x01" in pipe.tx,
            "mpremote never sent the raw-paste probe; tx={!r}".format(pipe.tx[:200]),
        )

        remote = _remote_name("bin")
        _remove_if_exists(transport, remote)
        try:
            chunk_size = 256
            expected_chunks = (len(PAYLOAD) + chunk_size - 1) // chunk_size
            _check(expected_chunks > 1, "test payload must span multiple chunks")

            write_progress = []
            transport.fs_writefile(
                remote,
                PAYLOAD,
                chunk_size=chunk_size,
                progress_callback=lambda done, total: write_progress.append((done, total)),
            )
            _check(
                len(write_progress) == expected_chunks,
                "fs_writefile chunk count {} != {}".format(
                    len(write_progress), expected_chunks
                ),
            )
            _check(
                write_progress[-1] == (len(PAYLOAD), len(PAYLOAD)),
                "fs_writefile progress ended at {!r}, expected {}".format(
                    write_progress[-1], (len(PAYLOAD), len(PAYLOAD))
                ),
            )

            _check(transport.fs_exists(remote), "uploaded file not found via fs_stat")
            st = transport.fs_stat(remote)
            _check(
                st.st_size == len(PAYLOAD),
                "fs_stat st_size {} != {}".format(st.st_size, len(PAYLOAD)),
            )

            read_progress = []
            got = bytes(
                transport.fs_readfile(
                    remote,
                    chunk_size=chunk_size,
                    progress_callback=lambda done, total: read_progress.append((done, total)),
                )
            )
            _check(
                got == PAYLOAD,
                "binary roundtrip mismatch: got {} bytes, expected {}; first diff at {}".format(
                    len(got),
                    len(PAYLOAD),
                    next(
                        (i for i, (a, b) in enumerate(zip(got, PAYLOAD)) if a != b),
                        min(len(got), len(PAYLOAD)),
                    ),
                ),
            )
            _check(
                len(read_progress) >= expected_chunks,
                "fs_readfile returned {} chunks, expected at least {}".format(
                    len(read_progress), expected_chunks
                ),
            )
            read_deltas = [
                0 if i == 0 else read_progress[i][0] - read_progress[i - 1][0]
                for i in range(len(read_progress))
            ]
            _check(
                all(delta <= chunk_size for delta in read_deltas),
                "fs_readfile returned a chunk larger than {}: {}".format(
                    chunk_size, read_deltas
                ),
            )
            _check(
                read_progress[-1] == (len(PAYLOAD), len(PAYLOAD)),
                "fs_readfile progress ended at {!r}, expected {}".format(
                    read_progress[-1], (len(PAYLOAD), len(PAYLOAD))
                ),
            )

            # Shorter overwrite must truncate the previous file contents.
            small = b"\x00\xffshort\x04\r\n"
            transport.fs_writefile(remote, small, chunk_size=chunk_size)
            got_small = bytes(transport.fs_readfile(remote, chunk_size=chunk_size))
            _check(got_small == small, "overwrite/truncate mismatch: {!r}".format(got_small))
        finally:
            _remove_if_exists(transport, remote)


def test_ls_cp_rm_commands():
    """Drive mpremote fs ls/cp/rm command layer in both local/remote directions."""
    with tempfile.TemporaryDirectory(prefix="mpremote_pipe_") as tmpdir:
        local_src = os.path.join(tmpdir, "upload.bin")
        local_dst = os.path.join(tmpdir, "download.bin")
        with open(local_src, "wb") as f:
            f.write(PAYLOAD)

        with open_transport() as (transport, pipe):
            state = DummyState(transport)
            remote = _remote_name("cp")
            _remove_if_exists(transport, remote)
            try:
                # cp local -> remote (same path as "mpremote cp local :remote").
                _run_fs(state, "cp", [local_src, ":" + remote])
                _check(transport.fs_exists(remote), "cp upload did not create remote file")
                _check(
                    not transport.fs_isdir(remote),
                    "cp upload destination was reported as a directory",
                )

                # ls through mpremote's fs command layer.
                ls_out = _run_fs(state, "ls", [""])
                _check(
                    remote in ls_out,
                    "ls output missing {!r}: {!r}".format(remote, ls_out),
                )
                entries = {entry.name: entry for entry in transport.fs_listdir("")}
                _check(remote in entries, "fs_listdir missing {!r}".format(remote))
                _check(
                    (entries[remote].st_mode & 0x4000) == 0,
                    "regular file reported with directory mode 0x{:x}".format(
                        entries[remote].st_mode
                    ),
                )

                # cp remote -> local.
                _run_fs(state, "cp", [":" + remote, local_dst])
                with open(local_dst, "rb") as f:
                    downloaded = f.read()
                _check(
                    downloaded == PAYLOAD,
                    "cp download mismatch: got {} bytes, expected {}".format(
                        len(downloaded), len(PAYLOAD)
                    ),
                )

                # rm through mpremote's fs command layer.
                _run_fs(state, "rm", [remote])
                _check(
                    not transport.fs_exists(remote),
                    "remote file still exists after fs rm",
                )
                names = [entry.name for entry in transport.fs_listdir("")]
                _check(remote not in names, "remote file still listed after fs rm")
            finally:
                _remove_if_exists(transport, remote)


def test_directory_and_utf8():
    with open_transport() as (t, pipe):
        t.fs_mkdir('/src')
        _check(t.fs_isdir('/src'), 'stat did not report a directory')
        name = "中文'1.py"
        path = '/src/' + name
        data = ("print('你好')\n" * 60).encode()
        t.fs_writefile(path, data)
        _check([entry.name for entry in t.fs_listdir('/src')] == [name], 'UTF-8 name mismatch')
        _check(t.fs_readfile(path) == data, 'UTF-8 script mismatch')
        t.exec('import os\nos.rename(%r, \'/src/main.py\')' % path)
        t.fs_touchfile('/src/main.py')
        _check(t.fs_readfile('/src/main.py') == data, 'rename or touch changed contents')
        t.fs_rmfile('/src/main.py')
        t.fs_rmdir('/src')
        _check(not t.fs_exists('/src'), 'directory still exists')


def test_capacity():
    with open_transport() as (t, pipe):
        t.exec('import os')
        block, _, total = t.eval("os.statvfs('/')[0:3]")
        limit = min(65535, block * total)
        data = (bytes(range(256)) * 256)[:limit]
        t.fs_writefile('full', data, chunk_size=1024)
        _check(t.fs_stat('full').st_size == limit, 'incorrect max size')
        _check(t.fs_readfile('full', chunk_size=1024) == data, 'capacity roundtrip mismatch')
        t.exec("f=open('full','r+b')\nf.seek(510)\nf.write(b'PATCH')\nf.close()")
        _check(t.fs_readfile('full', chunk_size=1024) == data[:510] + b'PATCH' + data[515:],
               'partial overwrite damaged suffix')
        t.exec("with open('full','ab') as f:\n"
               "    try:\n        f.write(b'!')\n        assert False\n"
               "    except OSError as e:\n        assert e.errno == 27\n")
        _check(t.fs_stat('full').st_size == limit, 'overflow changed file length')
        t.fs_rmfile('full')


def test_relocation_and_space():
    with open_transport() as (t, pipe):
        t.exec('import os, fs')
        block, _, total = t.eval("os.statvfs('/')[0:3]")
        # Free a leading sector, forcing growth into an overlapping extent on MPFS2.
        t.fs_writefile('gap', b'g')
        data = b''.join(bytes([i]) * 512 for i in range(10))
        t.fs_writefile('moving', data, chunk_size=512)
        t.fs_writefile('guard', b'keep')
        t.fs_rmfile('gap')
        t.exec("with open('moving','ab') as f:\n    f.write(b'end')\n")
        t.exec('fs.mount()')
        _check(t.fs_readfile('moving') == data + b'end', 'overlap during growth')
        if block == 512:
            t.exec("with open('moving','r+b') as f:\n"
                   "    try:\n        f.truncate(%d)\n        assert False\n"
                   "    except OSError as e:\n        assert e.errno == 28\n" % (total * block))
            _check(t.fs_readfile('moving') == data + b'end', 'ENOSPC changed contents')
        _check(t.fs_readfile('guard') == b'keep', 'adjacent file changed')
        t.exec("os.mkdir('sub')\nos.chdir('sub')\nf=open('/moving','ab')")
        t.enter_raw_repl(soft_reset=True)
        t.exec("import os\nassert os.getcwd() == '/'\nf=open('moving','r+b')\nf.close()")
        _check(t.fs_readfile('moving') == data + b'end', 'reset lost file data')


def main():
    host_bin = resolve_host_bin()
    print("mpremote version: {} ({})".format(mpremote.__version__, mpremote.__file__))
    print("host simulator: {}".format(host_bin))
    if not os.path.exists(host_bin):
        print("host simulator not found: {}".format(host_bin), file=sys.stderr)
        return 2

    tests = [
        ("transport_and_binary_roundtrip", test_transport_and_binary_roundtrip),
        ("ls_cp_rm_commands", test_ls_cp_rm_commands),
        ("directory_and_utf8", test_directory_and_utf8),
        ("capacity", test_capacity),
        ("relocation_and_space", test_relocation_and_space),
    ]
    failures = []
    for name, test in tests:
        try:
            test()
        except Exception:
            failures.append(name)
            print("[FAIL] {}".format(name))
            traceback.print_exc()
        else:
            print("[ OK ] {}".format(name))

    if failures:
        print("\n{} test(s) failed: {}".format(len(failures), ", ".join(failures)))
        return 1
    print("\nAll mpremote pipe tests passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
