#!/usr/bin/env python3
"""Check Steam Frame ELFs against the pinned Steam Runtime ARM64 sysroot.

The binary must be AArch64, use the glibc 2.31 interpreter and symbol floor,
and carry no dynamic libstdc++ dependency. Direct NEEDED libraries may be in
the package or in the sniper sysroot used by Steam Linux Runtime 4.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys

GLIBC_MAX = (2, 31)
GLIBCXX_MAX = (0,)  # static libc++: no libstdc++ symbol versions at all
INTERPRETER = "/lib/ld-linux-aarch64.so.1"
BASE_RUNTIME = {
    "libc.so.6", "libm.so.6", "libdl.so.2", "libpthread.so.0", "librt.so.1",
    "ld-linux-aarch64.so.1",
}


def readelf() -> str:
    for name in ("llvm-readelf", "llvm-readelf-18", "aarch64-linux-gnu-readelf"):
        found = shutil.which(name)
        if found:
            return found
    sys.exit("no readelf for AArch64 (install binutils-aarch64-linux-gnu)")


def run(tool, *args):
    return subprocess.run([tool, *args], check=True, capture_output=True, text=True).stdout


def version(text):
    return tuple(int(part) for part in text.split("."))


def sysroot_library(sysroot, name):
    directories = (
        "usr/lib/aarch64-linux-gnu",
        "lib/aarch64-linux-gnu",
        "usr/lib",
        "lib",
    )
    return next(
        (os.path.join(sysroot, directory, name)
         for directory in directories
         if os.path.exists(os.path.join(sysroot, directory, name))),
        None,
    )


def check(tool, name, path, package_dir, sysroot):
    problems = []
    header = run(tool, "-h", path)
    machine = re.search(r"Machine:\s+(.*)", header).group(1).strip()
    if "AArch64" not in machine:
        problems.append(f"machine is {machine}")
    kind = re.search(r"Type:\s+(\S+)", header).group(1)
    programs = run(tool, "-l", path)
    interp = re.search(r"Requesting program interpreter: ([^\]]+)\]", programs)
    interpreter = interp.group(1) if interp else None
    if kind in ("EXEC", "DYN") and interpreter is None and not name.startswith("lib"):
        problems.append("executable without an interpreter")
    if interpreter and interpreter != INTERPRETER:
        problems.append(f"interpreter is {interpreter}")
    if interpreter and not os.path.exists(os.path.join(sysroot, interpreter.lstrip("/"))):
        problems.append(f"interpreter is missing from the Steam Runtime sysroot: {interpreter}")

    dynamic = run(tool, "-d", path)
    needed = re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", dynamic)
    runpath = re.findall(r"\((?:RUNPATH|RPATH)\)\s+Library (?:runpath|rpath): \[([^\]]+)\]", dynamic)
    for entry in ":".join(runpath).split(":"):
        if entry and not entry.startswith("$ORIGIN"):
            problems.append(f"runpath {entry} points outside the package")
    runtime = []
    for library in needed:
        if library in BASE_RUNTIME:
            runtime.append(library)
            continue
        bundled = os.path.exists(os.path.join(package_dir, library))
        if bundled:
            if "$ORIGIN" not in "".join(runpath):
                problems.append(f"NEEDED {library} is bundled but there is no $ORIGIN runpath")
            continue
        if sysroot_library(sysroot, library):
            runtime.append(library)
        else:
            problems.append(f"NEEDED {library} is neither in the package nor the Steam Runtime sysroot")

    versions = run(tool, "-V", path)
    glibc = sorted({version(v) for v in re.findall(r"GLIBC_([0-9.]+)", versions)})
    glibcxx = sorted({version(v) for v in re.findall(r"GLIBCXX_([0-9.]+)", versions)})
    if glibc and glibc[-1] > GLIBC_MAX:
        problems.append(f'needs GLIBC_{".".join(map(str, glibc[-1]))}')
    if glibcxx and glibcxx[-1] > GLIBCXX_MAX:
        problems.append(f'needs GLIBCXX_{".".join(map(str, glibcxx[-1]))}')
    return {
        "name": name,
        "machine": machine,
        "type": kind,
        "interpreter": interpreter,
        "needed": needed,
        "steam_runtime": runtime,
        "runpath": runpath,
        "max_glibc": ".".join(map(str, glibc[-1])) if glibc else None,
        "max_glibcxx": ".".join(map(str, glibcxx[-1])) if glibcxx else None,
        "problems": problems,
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--sysroot", required=True)
    parser.add_argument("--output")
    parser.add_argument("files", nargs="+")
    args = parser.parse_args()
    tool = readelf()
    results = []
    for item in args.files:
        name, path = item.split("=", 1)
        results.append(check(tool, name, path, os.path.dirname(os.path.abspath(path)), args.sysroot))
    for result in results:
        status = "ok" if not result["problems"] else "FAIL: " + "; ".join(result["problems"])
        print(
            f'{result["name"]}: {result["machine"]}, interp {result["interpreter"]}, '
            f'GLIBC {result["max_glibc"]}, GLIBCXX {result["max_glibcxx"]}, '
            f'NEEDED {" ".join(result["needed"])}: {status}'
        )
    if args.output:
        with open(args.output, "w", encoding="utf-8") as out:
            json.dump(results, out, indent=2)
    return 1 if any(result["problems"] for result in results) else 0


if __name__ == "__main__":
    sys.exit(main())