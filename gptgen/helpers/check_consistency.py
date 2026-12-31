#!/usr/bin/env python3
"""Cross-file consistency checks for the gptgen tree (standard library only).

Verifies the chains that used to drift: versions, Opt -> cli_options ->
parse_args -> README, declaration/definition pairing, @api-extension coverage,
test.sh artifact cleanup, and the absence of stale patch markers.
Scope note: the declaration/definition pairing covers [[nodiscard]] declarations
that end in ';'. constexpr and inline definitions that live entirely in the
header are intentionally outside that rule - they are their own definition.
"""
import argparse
import re
import sys
from pathlib import Path

SOURCES = ["gptgen.cpp", "gptgen_core.cpp", "gptgen_core.hpp", "guid.hpp",
           "unit_tests.cpp", "fuzz_parsers.cpp", "test.sh", "build-msys2.sh",
           "CMakeLists.txt", "helpers/check_imports.py", "helpers/syntax_check.sh"]


class Report:
    def __init__(self):
        self.n = 0
        self.bad = []

    def check(self, ok, msg):
        self.n += 1
        if not ok:
            self.bad.append(msg)

    def done(self):
        for m in self.bad:
            print("FAIL:", m)
        print(f"consistency: {self.n - len(self.bad)}/{self.n} checks passed")
        return 1 if self.bad else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=".")
    a = ap.parse_args()
    root = Path(a.root)
    rd = lambda n: (root / n).read_text(encoding="utf-8", errors="replace")
    r = Report()

    cmake, core_h, core_c = rd("CMakeLists.txt"), rd("gptgen_core.hpp"), rd("gptgen_core.cpp")
    cli, tests, sh, readme = rd("gptgen.cpp"), rd("unit_tests.cpp"), rd("test.sh"), rd("README.md")
    log = rd("ChangeLog")

    m = re.search(r"project\(gptgen VERSION ([0-9.]+)", cmake)
    ver = m.group(1) if m else None
    r.check(ver is not None, "CMake project VERSION not found")
    if ver:
        r.check(f'#  define GPTGEN_VERSION "{ver}"' in cli or f'#define GPTGEN_VERSION "{ver}"' in cli,
                "gptgen.cpp fallback version differs from CMake")
        r.check(f"gptgen v{ver}" in readme, "README title version differs from CMake")
        r.check(f"version {ver}" in log, "ChangeLog has no entry for the CMake version")
        versions = re.findall(r"^version ([0-9.]+)\s*$", log, re.M)
        r.check(bool(versions) and versions[0] == ver,
        f"ChangeLog newest entry is {versions[0] if versions else None}, CMake says {ver}")

    enum = re.search(r"enum class Opt : int \{(.*?)\};", core_h, re.S)
    r.check(enum is not None, "Opt enum not found")
    ids = set(re.findall(r"\w+", enum.group(1))) if enum else set()
    table = re.search(r"cli_options\{\{(.*?)\}\};", core_h, re.S)
    r.check(table is not None, "cli_options table not found")
    used = set(re.findall(r"Opt::(\w+)", table.group(1))) if table else set()
    r.check(used <= ids, f"cli_options references unknown Opt ids: {sorted(used - ids)}")
    r.check(ids - used == set(), f"Opt ids absent from cli_options: {sorted(ids - used)}")
    handled = set(re.findall(r"case Opt::(\w+):", core_c))
    r.check(used - handled == set(), f"options not handled in parse_args: {sorted(used - handled)}")
    for long in re.findall(r'"(--[a-z-]+)"', table.group(1) if table else ""):
        r.check(long in readme, f"{long} is missing from the README option table")

    decl = re.findall(r"^\[\[nodiscard\]\][^;{]*?\b(\w+)\s*\([^;{]*\)\s*(?:const\s*)?(?:noexcept\s*)?;",
                      core_h, re.M)
    # One signature pattern, two passes: the two near-identical regexes used
    # to be able to drift apart from each other.
    def defined(name, text):
        return re.search(r"\b" + name + r"\s*\([^;{]*?\)\s*(?:const\s*)?(?:noexcept\s*)?\{",
                         text, re.S)
    for name in sorted(set(decl)):
        r.check(defined(name, core_c) or defined(name, core_h),
                f"{name} is declared but never defined")

    # The marker must be paired with the DECLARATION that follows it, not with
    # "the first word followed by ( in the next 400 bytes" - prose in a comment
    # used to be able to satisfy that check with an unrelated name.
    h_lines = core_h.split("\n")
    for i, ln in enumerate(h_lines):
        if "@api-extension" not in ln:
            continue
        j = i + 1
        while j < len(h_lines) and (not h_lines[j].strip() or h_lines[j].strip().startswith("//")):
            j += 1
        decl = ""
        while j < len(h_lines) and ";" not in decl and "{" not in decl and j - i < 12:
            decl += h_lines[j] + " "
            j += 1
        sym = re.search(r"(\w+)\s*\(", decl)
        r.check(sym is not None, f"@api-extension at line {i + 1} is not followed by a declaration")
        if sym:
            r.check(sym.group(1) in tests, f"@api-extension {sym.group(1)} has no unit test")

    artifacts = set(re.findall(r"of=([\w./-]+)", sh)) | set(re.findall(r"mkimg (\S+)", sh))
    artifacts |= set(re.findall(r"--output-dir (\S+)", sh)) | set(re.findall(r"--log-file (\S+)", sh))
    artifacts |= set(re.findall(r"> (\w+\.(?:txt|log))", sh))
    listed_tokens = set((" ".join(re.findall(r'IMAGES="([^"]*)"', sh, re.S) + re.findall(r'DIRS="([^"]*)"', sh, re.S))).split())
    for art in sorted(artifacts):
        base = art.split("/")[-1]
        if base.startswith("-") or not base:
            continue
        r.check(base in listed_tokens, f"test.sh creates {art} but never cleans it up")

    for name in SOURCES:
        txt = rd(name)
        r.check(not re.search(r"\b(TODO|FIXME|XXX|HACK)\b", txt), f"{name} carries a stub marker")
        r.check(not re.search(r"@(?:patch|stale)\b|\bpatch1\b", txt), f"{name} carries a patch annotation")
        r.check(not re.search(r"\bv[1-4]\s*:", txt), f"{name} carries a patch-pass marker")

    build = rd("build-msys2.sh")
    r.check("replace_literal gptgen_core.cpp" not in build,
            "build-msys2.sh still patches the sources instead of using GPTGEN_NATIVE_IO")
    r.check("GPTGEN_NATIVE_IO" in build, "build-msys2.sh does not pass GPTGEN_NATIVE_IO")
    r.check("NOMINMAX" in cmake, "CMake does not define NOMINMAX for Windows")
    r.check("struct Error : std::exception" in core_h, "Error is not a std::exception")
    r.check("crc32_update" in core_h, "streaming CRC is not named crc32_update")
    # EndingLBA is inclusive: start == end is ONE sector. Only a GPT-side
    # rejection would be wrong; the MBR-side "partition ... has zero length"
    # check is correct and must stay (a substring test conflated the two).
    gpt_zero = ("GPT entry {} has zero length" in core_c) or \
               ("if (en == s)" in core_c) or ("if (en <= s)" in core_c)
    r.check(not gpt_zero,
            "validate_entries rejects one-sector entries (EndingLBA is inclusive)")
    r.check("has zero length (corrupted MBR/EBR?)" in core_c,
            "validate_layout lost the MBR zero-length partition check")

    r.check(("opt->lo" not in core_c) or ("lo{0}" in core_h),
            "parse_args uses CliOption::lo but the struct does not declare it")
    for mm in re.finditer(r"(?i)\b(?:gptgen|version)\s+v?([0-9]+\.[0-9]+\.[0-9]+)", readme):
        r.check(mm.group(1) == ver, f"README prose says {mm.group(1)}, CMake says {ver}")
    banner = re.search(r"\*\s*gptgen\s+([0-9]+\.[0-9]+\.[0-9]+)", core_h)
    r.check(banner is not None and banner.group(1) == ver,
            "gptgen_core.hpp banner version differs from CMake")
    stages = re.search(r"enum class VerifyStage : int \{(.*?)\};", core_h, re.S)
    n_stages = len(re.findall(r"\w+", stages.group(1))) if stages else 0
    declared = re.search(r"verify_stage_count = (\d+)", core_h)
    r.check(declared is not None and int(declared.group(1)) == n_stages,
            "verify_stage_count does not match the VerifyStage enumerators")
    r.check("require_bytes" in core_c, "the shared span precondition guard is missing")
    r.check("backup_path(o)" in cli, "the CLI does not use the shared backup path boundary")
    r.check("percent_of" in core_h, "the shared percentage helper is missing")
    # The macro must reach the compiler as a STRING LITERAL: -DGPTGEN_VERSION="1.3.8".
    # Dropping the escaped quotes makes it a floating-point token and breaks the build.
    syntax = rd("helpers/syntax_check.sh")
    r.check(chr(92) + '"$PROJ_VER' + chr(92) + '"' in syntax,
            "syntax_check.sh must pass GPTGEN_VERSION as a quoted string literal")
    # The layout rule and the boot signature must not spread again.
    r.check("first_usable_lba" in core_h and "min_medium_blocks" in core_h,
            "the GPT layout accessors are missing from the header")
    for nm, txt in (("gptgen_core.cpp", core_c), ("gptgen.cpp", cli)):
        r.check(re.search(r"table_len \+ 2", txt) is None,
                nm + " computes FirstUsableLBA inline instead of using the accessor")
        r.check(re.search(r"disk_len - \(table_len \+ 1", txt) is None,
                nm + " computes the backup-entry LBA inline")
    r.check(core_c.count("has_boot_signature") >= 2,
            "the 0x55AA rule is not shared by the reader and the verifier")
    r.check("is_extended_type" in core_c, "the extended-type triple is duplicated")
    r.check("void write_file(" in tests, "unit tests still carry the ofstream boilerplate")
    r.check("cxx_syntax()" in rd("helpers/syntax_check.sh"),
            "syntax_check.sh still repeats the compile line per branch")
    # The helpers/ move once broke five call sites at once: every script path
    # referenced by CMake, CI or the build script must actually exist.
    for ref in re.findall(r"\$\{CMAKE_CURRENT_SOURCE_DIR\}/([\w./-]+\.(?:py|sh))", cmake):
        r.check((root / ref).is_file(), f"CMake references missing {ref}")
    for ref in re.findall(r"\$PROJECT_DIR/([\w./-]+\.(?:py|sh))", build):
        r.check((root / ref).is_file(), f"build-msys2.sh references missing {ref}")
    ci = rd(".github/workflows/ci.yml")
    for ref in re.findall(r"bash ([\w./-]+\.sh)", ci):
        r.check((root / ref).is_file(), f"ci.yml references missing {ref}")

    return r.done()



if __name__ == "__main__":
    sys.exit(main())
