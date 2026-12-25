#!/usr/bin/env python3
"""Build the stc32g_mpy firmware with Keil C251 (command line, no uVision).

The build uses the Keil C251 toolchain installed under ``KEIL_ROOT`` (default
``D:/KEIL5/KEIL251``).  It copies the C251 compiler/assembler/linker into the
build directory, applies the one-byte STC extended-interrupt patch to the
private copy (the installed toolchain is left untouched) and points a private
TOOLS.INI at the copy so the existing Keil licence keeps working.

The interrupt patch lifts the C251 0..31 interrupt number limit to 0..255
(the same change as STC's "Keil 中断号拓展" tool), which the STC32G144K246
needs for the TIM9/TIM10 vector (98).  Only the private copy is modified.

Usage:
    python tools/keil/build.py [--clean] [--jobs N] [--fs internal|w25qxx|none]
                               [--optimize speed|size] [-v]
"""

import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
LIBROOT = os.path.join(ROOT, "third_party", "seekfree_repo",
                       "Seekfree_STC32G144K_100Pin_Opensource_Library",
                       "libraries")
BUILD = os.path.join(ROOT, "build-keil")
TOOL = os.path.join(BUILD, "keil-tool")
OUT = os.path.join(BUILD, "out")

FLASH_START = 0xFC2800      # STC32G144K246 internal EEPROM/flash base
FLASH_END = 0xFFFFFF        # last byte of the 246 KiB code/constant window
MIN_EEPROM = 2 * 1024      # smallest user EEPROM setting in STC-ISP
FS_BACKENDS = {"none": 0, "w25qxx": 1, "internal": 2}
FS_SUFFIX = {"w25qxx": "_w25qxx", "none": "_none"}

# Extended-interrupt patch offsets (C251 V5.60.0.0).
IRQ_PATCH_OFFSET = 0xD1D01
IRQ_PATCH_OLD = 0x1F
IRQ_PATCH_NEW = 0xFF

LIB_SRCS = [
    "zf_driver/zf_driver_gpio.c",
    "zf_driver/zf_driver_delay.c",
    "zf_driver/zf_driver_timer.c",
    "zf_driver/zf_driver_adc.c",
    "zf_driver/zf_driver_pwm.c",
    "zf_driver/zf_driver_uart.c",
    "zf_driver/zf_driver_usb_cdc.c",
    "zf_common/zf_common_clock.c",
    "zf_components/stc32g_usb_lib/usb.c",
    "zf_components/stc32g_usb_lib/usb_desc.c",
    "zf_components/stc32g_usb_lib/usb_req_std.c",
    "zf_components/stc32g_usb_lib/usb_req_class.c",
    "zf_components/stc32g_usb_lib/usb_req_vendor.c",
    "zf_components/stc32g_usb_lib/util.c",
]


def find_keil_root():
    cands = [
        os.environ.get("KEIL_ROOT"),
        r"D:\KEIL5\KEIL251",
        r"C:\KEIL5\KEIL251",
        r"C:\Keil_v5\C251" if os.path.isfile(r"C:\Keil_v5\C251\BIN\C251.EXE") else None,
        r"C:\KEIL\C251",
    ]
    for c in cands:
        if not c:
            continue
        c = os.path.abspath(c)
        # Accept either the Keil root (with C251/BIN/C251.EXE) or a C251 dir.
        if os.path.isfile(os.path.join(c, "C251", "BIN", "C251.EXE")):
            return c
        if os.path.isfile(os.path.join(c, "BIN", "C251.EXE")):
            return os.path.dirname(c)
    raise SystemExit("Keil C251 not found; set KEIL_ROOT to the Keil install "
                     "folder (the one containing C251\\BIN\\C251.EXE)")


def make_temp_env():
    tmp = os.path.join(BUILD, "tmp")
    os.makedirs(tmp, exist_ok=True)
    env = dict(os.environ)
    env["TMP"] = env["TEMP"] = env["TMPDIR"] = tmp
    return env


def prepare_tool(keil_root):
    """Copy C251 into build-keil/keil-tool and apply the IRQ patch."""
    tool_c251 = os.path.join(TOOL, "C251")
    c251_exe = os.path.join(tool_c251, "BIN", "C251.EXE")
    tools_ini = os.path.join(TOOL, "TOOLS.INI")
    src_c251 = os.path.join(keil_root, "C251")
    if not os.path.isfile(os.path.join(src_c251, "BIN", "C251.EXE")):
        raise SystemExit("no C251/BIN/C251.EXE under " + keil_root)

    if not os.path.isfile(c251_exe):
        print("copying C251 toolchain into", TOOL)
    os.makedirs(tool_c251, exist_ok=True)
    for sub in ("BIN", "INC", "LIB", "ASM"):
        dst = os.path.join(tool_c251, sub)
        if os.path.isdir(dst):
            continue  # already copied (BIN may already carry the patch)
        src = os.path.join(src_c251, sub)
        if os.path.isdir(src):
            shutil.copytree(src, dst)

    with open(c251_exe, "rb") as f:
        data = bytearray(f.read())
    if len(data) <= IRQ_PATCH_OFFSET:
        raise SystemExit("unexpected C251.EXE size; cannot apply IRQ patch")
    cur = data[IRQ_PATCH_OFFSET]
    if cur == IRQ_PATCH_OLD:
        data[IRQ_PATCH_OFFSET] = IRQ_PATCH_NEW
        with open(c251_exe, "wb") as f:
            f.write(data)
        print("patched private C251.EXE (interrupt range 0..255)")
    elif cur != IRQ_PATCH_NEW:
        raise SystemExit(
            "C251.EXE version mismatch: byte %#x is %#x (expected %#x or %#x). "
            "Use C251 V5.60.0.0 or run STC's interrupt extension tool manually."
            % (IRQ_PATCH_OFFSET, cur, IRQ_PATCH_OLD, IRQ_PATCH_NEW))

    # Private TOOLS.INI: same licence, PATH pointing at the private copy.
    if not os.path.isfile(tools_ini):
        src_ini = os.path.join(keil_root, "TOOLS.INI")
        with open(src_ini, "rb") as f:
            raw = f.read()
        try:
            text = raw.decode("gbk")
        except UnicodeDecodeError:
            text = raw.decode("latin-1")
        new_path = tool_c251 + "\\"
        text = re.sub(r'(?im)^(\s*PATH\s*=\s*")[^"]*(")',
                      lambda m: m.group(1) + new_path + m.group(2), text)
        with open(tools_ini, "wb") as f:
            f.write(text.encode("gbk", "replace"))
    return tool_c251


def collect_sources():
    srcs = []
    for d in (os.path.join(ROOT, "src"), os.path.join(ROOT, "firmware")):
        for fn in sorted(os.listdir(d)):
            if fn.endswith(".c"):
                srcs.append(os.path.join(d, fn))
    srcs += [os.path.join(LIBROOT, s.replace("/", os.sep)) for s in LIB_SRCS]
    return srcs


def remove_file(path):
    try:
        os.remove(path)
    except FileNotFoundError:
        pass


def clean_work(outdir):
    """Remove stale objects and firmware outputs before a build."""
    for pat in ("*.obj", "*.lst", "*.crf"):
        for p in glob.glob(os.path.join(outdir, pat)):
            remove_file(p)
    for ext in (".omf", ".map", ".hex", ".bin"):
        remove_file(os.path.join(outdir, "firmware" + ext))


def compile_one(c251, incdirs, env, outdir, src, optimize, defines):
    name = os.path.splitext(os.path.basename(src))[0]
    obj = os.path.join(outdir, name + ".obj")
    lst = os.path.join(outdir, name + ".lst")
    remove_file(obj)
    remove_file(lst)
    args = [c251, src] + defines + [
        "LARGE", "FLOAT64", "ROM(HUGE)", "WARNINGLEVEL(3)",
        "OPTIMIZE(9,%s)" % optimize.upper(), "OBJECTADVANCED", "BROWSE",
        "INCDIR(" + ";".join(incdirs) + ")", "DEBUG",
        "PRINT(" + lst + ")", "TABS(2)", "OBJECT(" + obj + ")"]
    r = subprocess.run(args, capture_output=True, env=env, cwd=outdir)
    txt = (r.stdout + r.stderr).decode("gb18030", "replace")
    bad = (r.returncode not in (0, 1) or
           any("*** ERROR" in l or "FATAL-ERROR" in l for l in txt.splitlines()))
    if not bad and not os.path.isfile(obj):
        bad = True
        txt += "\n*** ERROR: C251 produced no object file\n"
    if bad:
        remove_file(obj)      # never let a later link pick up a stale/partial obj
    return name, bad, txt


def assemble_start(a251, env, outdir):
    src = os.path.join(ROOT, "firmware", "keil_compat", "START251.A51")
    obj = os.path.join(outdir, "start.obj")
    lst = os.path.join(outdir, "start.lst")
    remove_file(obj)
    remove_file(lst)
    args = [a251, src, "MODSRC",
            "INCDIR(" + os.path.join(LIBROOT, "zf_common") + ";" +
            os.path.join(TOOL, "C251", "ASM") + ")",
            "SET(LARGE,ROMHUGE)", "DEBUG",
            "PRINT(" + lst + ")",
            "OBJECT(" + obj + ")", "EP"]
    r = subprocess.run(args, capture_output=True, env=env, cwd=outdir)
    txt = (r.stdout + r.stderr).decode("gb18030", "replace")
    bad = r.returncode != 0 or any(
        "*** ERROR" in l or "FATAL-ERROR" in l for l in txt.splitlines())
    if bad or not os.path.isfile(obj):
        remove_file(obj)
        sys.stderr.write(txt)
        raise SystemExit("A251 failed")


def read_config():
    """Read filesystem backend / internal flash size from src/mpy_config.h."""
    cfg = os.path.join(ROOT, "src", "mpy_config.h")
    backend = 2
    sectors = 32
    try:
        text = open(cfg, "r", encoding="utf-8", errors="ignore").read()
    except OSError:
        raise SystemExit("missing config header: " + cfg)
    m = re.search(r"^\s*#\s*define\s+MP_FS_BACKEND\s+(\S+)", text, re.M)
    if m:
        tok = m.group(1).strip()
        names = {"MP_FS_NONE": 0, "MP_FS_W25Q64": 1, "MP_FS_INTERNAL": 2}
        if tok in names:
            backend = names[tok]
        else:
            try:
                backend = int(tok, 0)
            except ValueError:
                raise SystemExit("cannot parse MP_FS_BACKEND value: " + tok)
    m = re.search(r"^\s*#\s*define\s+MP_INTERNAL_FLASH_SECTORS\s+(\d+)",
                  text, re.M)
    if m:
        sectors = int(m.group(1))
    if not (0 <= backend <= 2):
        raise SystemExit("MP_FS_BACKEND must be 0, 1 or 2")
    if not (2 <= sectors <= 128):
        raise SystemExit("MP_INTERNAL_FLASH_SECTORS must be 2..128")
    return backend, sectors


def eeprom_reserve(backend, sectors):
    return max(MIN_EEPROM, sectors * 512 if backend == 2 else 0)


def link_firmware(l251, env, outdir, flash_base, bank_gap=1):
    omf = os.path.join(outdir, "firmware.omf")
    mapf = os.path.join(outdir, "firmware.map")
    remove_file(omf)
    remove_file(mapf)
    objs = sorted(glob.glob(os.path.join(outdir, "*.obj")))
    if not objs:
        raise SystemExit("no object files to link")
    objargs = []
    for i, o in enumerate(objs):
        objargs.append(os.path.basename(o) + ("," if i + 1 < len(objs) else ""))
    # L251 can report L138 or mis-encode a short branch if a function
    # straddles a 64 KiB bank. Keep the bank ranges distinct.
    mem_range = ", ".join(
        "0x%06X-0x%06X" % (max(bank, flash_base),
                             FLASH_END if bank == 0xFF0000 else bank + 0xFFFF - bank_gap)
        for bank in range(flash_base & ~0xFFFF, FLASH_END + 1, 0x10000))
    args = [l251] + objargs + [
        "TO", "firmware.omf", "PRINT(firmware.map)", "CASE",
        # Interpreter recursion and indirect native calls defeat overlay analysis.
        "DISABLEWARNING(57,16,7,25)", "NOOVERLAY", "REMOVEUNUSED",
        "CLASSES (EDATA (0X0-0X3FFF), "
        "HDATA (0X0-0X3FFF, 0X10000-0X2FFFF), "
        "HCONST (" + mem_range + "), ECODE (" + mem_range + "))",
    ]
    r = subprocess.run(args, capture_output=True, env=env, cwd=outdir)
    txt = (r.stdout + r.stderr).decode("gb18030", "replace")
    if "*** ERROR" in txt or "FATAL-ERROR" in txt or r.returncode not in (0, 1):
        remove_file(omf)
        remove_file(mapf)
        sys.stderr.write(txt)
        raise SystemExit("L251 failed")
    if not os.path.isfile(omf) or not os.path.isfile(mapf):
        remove_file(omf)
        remove_file(mapf)
        raise SystemExit("L251 produced no firmware.omf/.map")
    # Packed INSEG routines can overrun the one-byte gap during relaxation.
    # Retry with more room, and never export an out-of-class image.
    with open(mapf, encoding="gb18030", errors="replace") as f:
        map_text = f.read()
    if "*** WARNING L29:" in map_text:
        if bank_gap == 1:
            print("L251 L29: retrying with 256-byte bank gaps")
            return link_firmware(l251, env, outdir, flash_base, 256)
        raise SystemExit("L251 placed a segment outside its class area; see firmware.map")
    return txt


def to_hex(oh, env, outdir, flash_base):
    hexp = os.path.join(outdir, "firmware.hex")
    remove_file(hexp)
    args = [oh, "firmware.omf", "HEXFILE(firmware.hex)", "HEX",
            "RANGE(0x%06X-0xFFFFFF)" % flash_base]
    r = subprocess.run(args, capture_output=True, env=env, cwd=outdir)
    if r.returncode != 0 or not os.path.isfile(hexp):
        remove_file(hexp)
        sys.stderr.write((r.stdout + r.stderr).decode("gb18030", "replace"))
        raise SystemExit("OH251 failed")


def parse_hex(path):
    """Validate/parse an Intel HEX file.

    Returns (mem, flat, lo, hi): the sparse address->byte map, the flat
    lo..hi image padded with 0xFF, and its bounds.
    """
    try:
        with open(path, "r", encoding="ascii", errors="strict") as f:
            text = f.read()
    except (OSError, UnicodeDecodeError) as e:
        raise SystemExit("cannot read HEX %s: %s" % (path, e))
    mem = {}
    base = 0
    eof = False
    for lineno, ln in enumerate(text.splitlines(), 1):
        ln = ln.strip()
        if not ln:
            continue
        if eof:
            raise SystemExit("%s:%d: data after EOF record" % (path, lineno))
        if not ln.startswith(":"):
            raise SystemExit("%s:%d: invalid HEX record" % (path, lineno))
        try:
            raw = bytes.fromhex(ln[1:])
        except ValueError:
            raise SystemExit("%s:%d: bad hex digits" % (path, lineno))
        if len(raw) < 5 or len(raw) != raw[0] + 5:
            raise SystemExit("%s:%d: bad record length" % (path, lineno))
        if sum(raw) & 0xFF:
            raise SystemExit("%s:%d: checksum mismatch" % (path, lineno))
        n, addr, rtype = raw[0], (raw[1] << 8) | raw[2], raw[3]
        d = raw[4:4 + n]
        if rtype == 0:
            for i, b in enumerate(d):
                a = base + addr + i
                if a > 0xFFFFFF:
                    raise SystemExit("%s:%d: address %X out of range"
                                     % (path, lineno, a))
                if a in mem and mem[a] != b:
                    raise SystemExit("%s:%d: conflicting data at %06X"
                                     % (path, lineno, a))
                mem[a] = b
        elif rtype == 2:
            if n != 2:
                raise SystemExit("%s:%d: bad type 02 record" % (path, lineno))
            base = ((d[0] << 8) | d[1]) << 4
        elif rtype == 4:
            if n != 2:
                raise SystemExit("%s:%d: bad type 04 record" % (path, lineno))
            base = ((d[0] << 8) | d[1]) << 16
        elif rtype == 1:
            if n != 0:
                raise SystemExit("%s:%d: bad EOF record" % (path, lineno))
            eof = True
        elif rtype in (3, 5):
            if n != 4:
                raise SystemExit("%s:%d: bad type %02X record"
                                 % (path, lineno, rtype))
        else:
            raise SystemExit("%s:%d: unsupported record type %02X"
                             % (path, lineno, rtype))
    if not eof:
        raise SystemExit("%s: missing EOF record" % path)
    if not mem:
        raise SystemExit("%s: no data records" % path)
    lo, hi = min(mem), max(mem)
    return mem, bytes(mem.get(a, 0xFF) for a in range(lo, hi + 1)), lo, hi


def validate_image(mem, lo, hi, flash_base, backend, code_const):
    """Check reserved flash range, size budget and reset vector."""
    if lo < FLASH_START or hi > FLASH_END:
        raise SystemExit("HEX range %06X..%06X outside flash %06X..%06X"
                         % (lo, hi, FLASH_START, FLASH_END))
    if flash_base < FLASH_START + MIN_EEPROM:
        raise SystemExit("code base %06X violates the STC-ISP 2 KiB EEPROM minimum"
                         % flash_base)
    if lo < flash_base:
        raise SystemExit("HEX data starts at %06X, inside reserved EEPROM %06X..%06X"
                         % (lo, FLASH_START, flash_base - 1))
    budget = FLASH_END + 1 - flash_base
    if code_const > budget:
        raise SystemExit("firmware too large: code+const %d > flash budget %d"
                         % (code_const, budget))
    vec = [mem.get(0xFF0000 + i) for i in range(3)]
    if any(b is None for b in vec):
        raise SystemExit("reset vector missing at FF0000")
    if vec[0] != 0x02:
        raise SystemExit("reset vector at FF0000 is not LJMP: %02X %02X %02X"
                         % tuple(vec))
    target = 0xFF0000 | ((vec[1] << 8) | vec[2])
    if target <= 0xFF0002 or target > FLASH_END or target not in mem:
        raise SystemExit("reset vector target %06X is not in the image"
                         % target)


def validate_layout(mem, map_text):
    """Compare reset and extended IRQ jumps with the L251 segment addresses."""
    vectors = ((0xFF0000, "?C_C51STARTUP"),
               (0xFF000B, "?PR?TM0_IRQHANDLER??ISR"),
               (0xFF00CB, "?PR?USB_ISR??USB"),
               (0xFF0313, "?PR?TM9_TM10_IRQHANDLER??ISR"))
    for addr, segment in vectors:
        match = re.search(r"^([0-9A-F]+)H +.* +" + re.escape(segment) + r"\s*$",
                          map_text, re.M | re.I)
        if not match:
            raise SystemExit("missing map segment: " + segment)
        target = int(match.group(1), 16)
        # C251 LJMP uses the current bank, EJMP carries all 24 address bits.
        jump = (b"\x02" + (target & 0xFFFF).to_bytes(2, "big")
                if target >> 16 == 0xFF and mem.get(addr) == 0x02
                else b"\x8a" + target.to_bytes(3, "big"))
        if target not in mem or any(mem.get(addr + i) != b for i, b in enumerate(jump)):
            raise SystemExit("bad vector %06X, expected %s at %06X" % (addr, segment, target))
        print("vector %06X -> %06X %s" % (addr, target, segment))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--clean", action="store_true", help="remove build-keil first")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--fs", choices=("internal", "w25qxx", "none"),
                    help="override MP_FS_BACKEND from mpy_config.h")
    ap.add_argument("--fs-probe", action="store_true",
                    help="build a read-only internal EEPROM probe in build-keil/probe (no main.py)")
    ap.add_argument("--optimize", choices=("speed", "size"), default="size",
                    help="C251 optimization goal (default: size)")
    ap.add_argument("--print-code-base", action="store_true",
                    help="print the firmware start address for the SDCC linker and exit")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    if args.fs_probe:
        if args.fs not in (None, "internal") or args.clean:
            ap.error("--fs-probe requires internal EEPROM and cannot be combined with --clean")
        args.fs = "internal"
    cfg_backend, sectors = read_config()
    backend = FS_BACKENDS[args.fs] if args.fs else cfg_backend
    reserve = eeprom_reserve(backend, sectors)
    flash_base = FLASH_START + reserve
    if args.print_code_base:
        print("0x%06X" % flash_base)
        return 0

    if args.clean and os.path.isdir(BUILD):
        shutil.rmtree(BUILD)
    out = os.path.join(BUILD, "probe") if args.fs_probe else OUT
    os.makedirs(out, exist_ok=True)
    env = make_temp_env()

    suffix = FS_SUFFIX.get(args.fs, "")
    if suffix:
        work = os.path.join(BUILD, "out-" + args.fs)  # out-w25qxx / out-none
    else:
        work = out
    os.makedirs(work, exist_ok=True)

    name = next(k for k, v in FS_BACKENDS.items() if v == backend)
    print("MP_FS_BACKEND=%s, STC-ISP EEPROM=%g KB, reserved %06X..%06X, code base %06X"
          % (name, reserve / 1024, FLASH_START, flash_base - 1, flash_base))
    print("optimize: %s" % args.optimize)

    keil_root = find_keil_root()
    tool_c251 = prepare_tool(keil_root)
    c251 = os.path.join(tool_c251, "BIN", "C251.EXE")
    a251 = os.path.join(tool_c251, "BIN", "A251.EXE")
    l251 = os.path.join(tool_c251, "BIN", "L251.EXE")
    oh = os.path.join(tool_c251, "BIN", "OH251.EXE")

    incdirs = [
        os.path.join(ROOT, "src"),
        os.path.join(ROOT, "firmware"),
        os.path.join(ROOT, "firmware", "override"),
        os.path.join(ROOT, "firmware", "keil_compat"),
        os.path.join(LIBROOT, "zf_common"),
        os.path.join(LIBROOT, "zf_driver"),
        os.path.join(LIBROOT, "zf_components", "stc32g_usb_lib"),
        os.path.join(tool_c251, "INC"),
    ]

    clean_work(work)
    if suffix:
        # Drop only this variant's previous copies, never firmware.* (internal).
        for ext in (".hex", ".bin", ".map", ".omf"):
            remove_file(os.path.join(out, "firmware" + suffix + ext))

    defines = []
    if args.fs_probe:
        print("Read-only EEPROM probe. ISP download may still erase EEPROM.")
        defines.append("DEFINE(MP_FS_BACKEND=2,MP_FS_PROBE=1)")
    elif args.fs:
        defines.append("DEFINE(MP_FS_BACKEND=%d)" % backend)

    srcs = collect_sources()
    print("compiling %d files with Keil C251 ..." % len(srcs))
    failed = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as ex:
        for name, bad, txt in ex.map(
                lambda s: compile_one(c251, incdirs, env, work, s,
                                      args.optimize, defines), srcs):
            if bad:
                failed.append(name)
                print("FAIL", name)
                for l in txt.splitlines():
                    if "ERROR" in l or "FATAL" in l:
                        print("  ", l)
            elif args.verbose:
                print("  ok", name)
    if failed:
        raise SystemExit("%d file(s) failed: %s" % (len(failed), ", ".join(failed)))

    assemble_start(a251, env, work)
    ltxt = link_firmware(l251, env, work, flash_base)
    m = re.search(r"Program Size:.*", ltxt)
    if not m:
        raise SystemExit("L251 output has no Program Size line")
    print(m.group(0))
    mc = re.search(r"\bconst=(\d+)", m.group(0))
    mk = re.search(r"\bcode=(\d+)", m.group(0))
    if not (mc and mk):
        raise SystemExit("cannot parse const/code from Program Size")
    const_bytes = int(mc.group(1))
    code_bytes = int(mk.group(1))
    code_const = const_bytes + code_bytes
    print("code+const: %d bytes (code=%d const=%d)"
          % (code_const, code_bytes, const_bytes))

    to_hex(oh, env, work, flash_base)
    mem, data, lo, hi = parse_hex(os.path.join(work, "firmware.hex"))
    validate_image(mem, lo, hi, flash_base, backend, code_const)
    with open(os.path.join(work, "firmware.map"), encoding="gb18030", errors="replace") as f:
        validate_layout(mem, f.read())
    with open(os.path.join(work, "firmware.bin"), "wb") as f:
        f.write(data)

    for ext in (".hex", ".bin", ".map", ".omf"):
        src = os.path.join(work, "firmware" + ext)
        if not os.path.isfile(src) and ext == ".omf":
            src = os.path.join(work, "FIRMWARE.OMF")
        if not os.path.isfile(src):
            raise SystemExit("missing build product: " + src)
        dst = os.path.join(out, "firmware" + suffix + ext)
        if os.path.abspath(src) != os.path.abspath(dst):
            shutil.copy2(src, dst)

    budget = FLASH_END + 1 - flash_base
    print("flash budget: %d/%d bytes used, %d free"
          % (code_const, budget, budget - code_const))
    print("firmware.hex: %d valid data bytes, flat %d bytes, %06X..%06X"
          % (len(mem), len(data), lo, hi))
    if suffix:
        print("outputs in %s: firmware%s.hex/.bin/.map/.omf"
              % (out, suffix))
    else:
        print("outputs in", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())