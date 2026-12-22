#!/usr/bin/env python3
"""Build the stc32g_mpy firmware with the free STC IDE C251 compiler.

The compiler is the self-developed C11 compiler shipped in the STC IDE
(https://stcide.stcaimcu.com).  Its JavaScript worker is downloaded by
tools/stc251/fetch_compiler.py into tools/stc251/compiler/ and is driven
headlessly by Node (tools/stc251/run.mjs).

Usage:
    python tools/stc251/build.py                # full firmware
    python tools/stc251/build.py --test clock   # small library smoke test
"""

import argparse
import json
import os
import runpy
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HERE = os.path.dirname(os.path.abspath(__file__))
COMPILER = os.path.join(HERE, "compiler")
RUNNER = os.path.join(HERE, "run.mjs")
LIBROOT = os.path.join(ROOT, "third_party", "seekfree_repo",
                       "Seekfree_STC32G144K_100Pin_Opensource_Library", "libraries")
TARGET = "STC32G144K246"

NODE_CANDIDATES = [
    os.environ.get("NODE"),
    "node",
    "node.exe",
    r"C:\Users\A2018\.dsh\dsh-runtimes\dsh-next-primary-runtime\dependencies\node\bin\node.exe",
]


def find_node():
    for c in NODE_CANDIDATES:
        if not c:
            continue
        p = shutil.which(c)
        if p:
            return p
        if os.path.isfile(c):
            return c
    raise SystemExit("Node.js not found; set NODE=path/to/node")


def rel(path):
    return os.path.relpath(path, ROOT).replace("\\", "/")


def read_text(path):
    with open(path, "rb") as f:
        data = f.read()
    for enc in ("utf-8-sig", "gb18030", "latin-1"):
        try:
            return data.decode(enc)
        except UnicodeDecodeError:
            pass
    return data.decode("utf-8", "replace")


def collect_headers(dirs, skip_names=()):
    out = []
    seen = set()
    for d in dirs:
        for fn in sorted(os.listdir(d)):
            if not fn.lower().endswith((".h", ".inc")):
                continue
            if fn.lower() in skip_names:
                continue
            p = os.path.join(d, fn)
            name = rel(p)
            if name in seen:
                continue
            seen.add(name)
            out.append(p)
    return out


def parse_ihex(text):
    """Intel HEX -> (bytes, base_address).  Returns possibly sparse addresses."""
    mem = {}
    base = 0
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith(":"):
            continue
        raw = bytes.fromhex(line[1:])
        count, addr, rtype = raw[0], (raw[1] << 8) | raw[2], raw[3]
        data = raw[4:4 + count]
        if rtype == 0:
            for i, b in enumerate(data):
                mem[base + addr + i] = b
        elif rtype == 1:
            break
        elif rtype == 2:
            base = ((data[0] << 8) | data[1]) << 4
        elif rtype == 4:
            base = ((data[0] << 8) | data[1]) << 16
    if not mem:
        return b"", 0
    lo, hi = min(mem), max(mem)
    buf = bytearray(hi - lo + 1)
    for a, b in mem.items():
        buf[a - lo] = b
    return bytes(buf), lo


def run_compile(files, include_paths, out_dir, target=TARGET, defines=None,
                opts=None, libs=None, verbose=False):
    os.makedirs(out_dir, exist_ok=True)
    req = {
        "id": "1",
        "mode": "full",
        "target": target,
        "proj": "stc_mpy",
        "ver": "headless",
        "files": [{"name": rel(p), "code": read_text(p)} for p in files],
        "libs": libs or [],
        "includePaths": [rel(p) for p in include_paths],
        "defines": defines or [],
        "opts": opts or {},
    }
    req_path = os.path.join(out_dir, "request.json")
    with open(req_path, "w", encoding="utf-8") as f:
        json.dump(req, f, ensure_ascii=False, indent=1)
    node = find_node()
    if verbose:
        print(f"compiling {len(files)} files with {target} ...")
    proc = subprocess.run([node, RUNNER, req_path], capture_output=True,
                          text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout[-4000:] + "\n" + proc.stderr[-4000:] + "\n")
        raise SystemExit("compiler worker failed (exit %d)" % proc.returncode)
    try:
        payload = json.loads(proc.stdout)
    except json.JSONDecodeError:
        sys.stderr.write(proc.stdout[-4000:] + "\n" + proc.stderr[-4000:] + "\n")
        raise SystemExit("compiler returned invalid JSON")
    if not payload.get("ok"):
        raise SystemExit("compiler worker error: %r" % (payload.get("error"),))
    res = payload.get("result", {})
    with open(os.path.join(out_dir, "result.json"), "w", encoding="utf-8") as f:
        json.dump(res, f, ensure_ascii=False, indent=1)
    if not res.get("success"):
        msg = res.get("error") or "unknown error"
        print("COMPILE FAILED:")
        print(msg)
        for e in (res.get("errors") or [])[:50]:
            print("  ", e)
        raise SystemExit(1)
    hex_text = res.get("hex", "")
    with open(os.path.join(out_dir, "firmware.hex"), "w", encoding="ascii",
              newline="\n") as f:
        f.write(hex_text + ("\n" if not hex_text.endswith("\n") else ""))
    data, base = parse_ihex(hex_text)
    with open(os.path.join(out_dir, "firmware.bin"), "wb") as f:
        f.write(data)
    with open(os.path.join(out_dir, "firmware.asm"), "w", encoding="utf-8",
              newline="\n") as f:
        f.write(res.get("asm", ""))
    print("build ok: %s  (%d bytes, base 0x%06X)" %
          (out_dir, len(data), base))
    mem = res.get("memReport") or {}
    if mem:
        print("memory report:")
        for k, v in sorted(mem.items()):
            print("  %-12s %s" % (k, v))
    warn = res.get("warnings") or []
    if warn:
        print("warnings (%d):" % len(warn))
        for w in warn[:20]:
            print("  ", w)
    return res


def default_opts():
    """Use the same user EEPROM boundary as the Keil build."""
    layout = runpy.run_path(os.path.join(ROOT, "tools", "keil", "build.py"))
    reserve = layout["eeprom_reserve"](*layout["read_config"]())
    start = layout["FLASH_START"]
    return {
        "codeBase": start + reserve,
        "eepromStart": start,
        "eepromSize": reserve,
        "eepromCode": False,
        "vecFollow": False,
        "atomicRangeProtect": False,
    }


def full_firmware(args):
    src_dir = os.path.join(ROOT, "src")
    fw_dir = os.path.join(ROOT, "firmware")
    lib_common = os.path.join(LIBROOT, "zf_common")
    lib_driver = os.path.join(LIBROOT, "zf_driver")
    lib_usb = os.path.join(LIBROOT, "zf_components", "stc32g_usb_lib")
    usb_srcs = [
        "zf_driver/zf_driver_gpio.c", "zf_driver/zf_driver_delay.c",
        "zf_driver/zf_driver_timer.c", "zf_driver/zf_driver_adc.c",
        "zf_driver/zf_driver_pwm.c", "zf_driver/zf_driver_uart.c",
        "zf_driver/zf_driver_usb_cdc.c",
        "zf_common/zf_common_clock.c",
        "zf_components/stc32g_usb_lib/usb.c",
        "zf_components/stc32g_usb_lib/usb_desc.c",
        "zf_components/stc32g_usb_lib/usb_req_std.c",
        "zf_components/stc32g_usb_lib/usb_req_class.c",
        "zf_components/stc32g_usb_lib/usb_req_vendor.c",
        "zf_components/stc32g_usb_lib/util.c",
    ]
    srcs = []
    for d in (src_dir, fw_dir):
        for fn in sorted(os.listdir(d)):
            if fn.endswith(".c"):
                srcs.append(os.path.join(d, fn))
    srcs += [os.path.join(LIBROOT, s) for s in usb_srcs]
    hdr_dirs = [src_dir, fw_dir, os.path.join(fw_dir, "override"),
                lib_common, lib_driver, lib_usb]
    headers = collect_headers(hdr_dirs, skip_names=("zf_common_debug.h",))
    # Use the trimmed debug override instead of the library debug module.
    headers.append(os.path.join(fw_dir, "override", "zf_common_debug.h"))
    files = headers + srcs
    include_paths = hdr_dirs
    out_dir = args.out or os.path.join(ROOT, "build-c251")
    res = run_compile(files, include_paths, out_dir, verbose=True,
                      opts=default_opts())
    return res


def test_clock(args):
    lib_common = os.path.join(LIBROOT, "zf_common")
    lib_driver = os.path.join(LIBROOT, "zf_driver")
    fw_dir = os.path.join(ROOT, "firmware")
    test_dir = os.path.join(HERE, "test")
    os.makedirs(test_dir, exist_ok=True)
    main_c = os.path.join(test_dir, "test_clock.c")
    with open(main_c, "w", encoding="utf-8") as f:
        f.write('''#include "zf_common_clock.h"
#include "zf_driver_delay.h"
#include "zf_driver_gpio.h"
void main(void)
{
    clock_init(SYSTEM_CLOCK_96M);
    gpio_init(IO_P52, GPO, 1, GPO_PUSH_PULL);
    while (1) {
        gpio_set_level(IO_P52, 0);
        system_delay_ms(200);
        gpio_set_level(IO_P52, 1);
        system_delay_ms(200);
    }
}
''')
    srcs = [main_c, os.path.join(lib_common, "zf_common_clock.c"),
            os.path.join(lib_driver, "zf_driver_delay.c"),
            os.path.join(lib_driver, "zf_driver_gpio.c"),
            os.path.join(fw_dir, "zf_compat.c")]
    hdr_dirs = [lib_common, lib_driver, os.path.join(fw_dir, "override")]
    headers = collect_headers(hdr_dirs, skip_names=("zf_common_debug.h",))
    headers.append(os.path.join(fw_dir, "override", "zf_common_debug.h"))
    include_paths = hdr_dirs + [test_dir]
    out_dir = args.out or os.path.join(ROOT, "build-c251-test")
    return run_compile(headers + srcs, include_paths, out_dir, verbose=True,
                       opts=default_opts())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", help="output directory")
    ap.add_argument("--test", choices=["clock"], help="run a smoke test")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if args.test == "clock":
        test_clock(args)
    else:
        full_firmware(args)


if __name__ == "__main__":
    main()
