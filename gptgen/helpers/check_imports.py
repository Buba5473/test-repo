#!/usr/bin/env python3
"""The native-dependency rule for gptgen, in one place (standard library only).

Reads the PE import and delay-import directories directly: no objdump, no
binutils, and it works for MSVC-built images too. Used by the CMake post-build
gate and by build-msys2.sh, so the policy cannot drift between the two.

  python3 helpers/check_imports.py gptgen.exe [--allow-dynamic] [--quiet]

Exit: 0 clean (or downgraded), 1 non-native runtime found, 2 cannot analyse.
"""
import argparse
import re
import sys
from pathlib import Path

# A MinGW/MSYS runtime reachable only through PATH is never acceptable: the
# loader may pick a copy built by a different toolchain than the executable.
DENY = re.compile(
    r"^(msys-2\.0|libstdc\+\+-6|libgcc_s_|libwinpthread|libc\+\+|libunwind"
    r"|libssp|libatomic|libgomp|libquadmath)", re.I)

NATIVE = {
    "ntdll.dll", "kernel32.dll", "kernelbase.dll", "ucrtbase.dll", "ucrtbased.dll",
    "msvcrt.dll", "msvcp_win.dll", "bcrypt.dll", "shell32.dll", "shlwapi.dll",
    "sechost.dll", "user32.dll", "win32u.dll", "gdi32.dll", "gdi32full.dll",
    "advapi32.dll", "ole32.dll", "oleaut32.dll", "combase.dll", "rpcrt4.dll",
    "ws2_32.dll", "crypt32.dll", "version.dll", "imm32.dll", "dbghelp.dll",
    "setupapi.dll", "cfgmgr32.dll", "iphlpapi.dll", "userenv.dll", "psapi.dll",
}
NATIVE_PREFIX = ("api-ms-win-", "ext-ms-win-", "vcruntime", "msvcp", "concrt", "msvcr")


def u16(b, o):
    return int.from_bytes(b[o:o + 2], "little")


def u32(b, o):
    return int.from_bytes(b[o:o + 4], "little")


def pe_imports(data):
    if data[:2] != b"MZ":
        raise ValueError("not an MZ image")
    pe = u32(data, 0x3C)
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a PE image")
    coff = pe + 4
    nsec, sizeopt = u16(data, coff + 2), u16(data, coff + 16)
    opt = coff + 20
    magic = u16(data, opt)
    if magic == 0x20B:
        dd = opt + 112
    elif magic == 0x10B:
        dd = opt + 96
    else:
        raise ValueError("unknown optional-header magic 0x%X" % magic)
    sections = []
    for i in range(nsec):
        s = opt + sizeopt + 40 * i
        vsize, vaddr = u32(data, s + 8), u32(data, s + 12)
        rsize, rptr = u32(data, s + 16), u32(data, s + 20)
        sections.append((vaddr, vsize or rsize, rptr))

    def off(rva):
        for vaddr, size, rptr in sections:
            if vaddr <= rva < vaddr + size:
                return rptr + (rva - vaddr)
        return None

    def name(rva):
        o = off(rva)
        if o is None or not (0 < o < len(data)):
            return None
        end = data.find(b"\0", o)
        if end < 0:
            return None
        return data[o:end].decode("ascii", "replace")

    out = []
    # (directory index, descriptor stride, offset of the name RVA)
    for index, stride, nameoff in ((1, 20, 12), (13, 32, 4)):
        rva, size = u32(data, dd + 8 * index), u32(data, dd + 8 * index + 4)
        if rva == 0:
            continue
        base = off(rva)
        if base is None:
            continue
        limit = (size // stride) if size else 4096
        for i in range(min(limit, 4096)):
            d = base + i * stride
            if d + stride > len(data):
                break
            nrva = u32(data, d + nameoff)
            if nrva == 0:
                break
            nm = name(nrva)
            if nm:
                out.append(nm)
    return out


def classify(dll):
    low = dll.lower()
    if DENY.match(low):
        return "FOREIGN"
    if low in NATIVE or low.startswith(NATIVE_PREFIX):
        return "native"
    return "unknown"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("--allow-dynamic", action="store_true",
                    help="diagnostic build: report a foreign runtime as a warning")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args()
    p = Path(a.exe)
    try:
        imports = pe_imports(p.read_bytes())
    except (OSError, ValueError, IndexError) as exc:
        print("FAIL: cannot analyse %s: %s" % (p, exc), file=sys.stderr)
        return 2
    if not imports:
        print("FAIL: %s lists no imports; refusing to report a pass" % p, file=sys.stderr)
        return 2
    bad, unknown = [], []
    for dll in imports:
        kind = classify(dll)
        if not a.quiet:
            print("  %-8s %s" % (kind, dll))
        if kind == "FOREIGN":
            bad.append(dll)
        elif kind == "unknown":
            unknown.append(dll)
    for dll in unknown:
        print("warn: %s is not a known Windows DLL; verify its origin" % dll, file=sys.stderr)
    if bad:
        msg = "non-native runtime DLLs: " + ", ".join(bad)
        if a.allow_dynamic:
            print("warn: " + msg + " (--allow-dynamic: diagnostics, not a release)",
                  file=sys.stderr)
            return 0
        print("FAIL: " + msg, file=sys.stderr)
        print("      link statically (-DBUILD_STATIC=ON) or fix PATH: the loader "
              "resolves these from any directory, not necessarily your toolchain",
              file=sys.stderr)
        return 1
    if not a.quiet:
        print("ok: only native Windows DLLs")
    return 0


if __name__ == "__main__":
    sys.exit(main())
