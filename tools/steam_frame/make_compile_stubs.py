#!/usr/bin/env python3
"""TEST ONLY: stand-ins for the disc-generated code, for the no-disc AArch64 check.

Without the disc there's no src/recomp/gen, so the hand-written code has no
recomp_funcs.h to include and the program has nothing to link the lifted
functions against. This writes both into the build tree:

  recomp_funcs.h   the same shape tools/recomp writes: recomp_types.h, then
                   void sub_XXXXXXXX(void) for every name the hand-written
                   code mentions
  recomp_stub.c    a weak empty body for each of those, so the hand-written
                   definitions (some made by macros) win, plus the dispatch
                   entry points

The bodies do nothing. The binary they make can't run the game and is never
packaged; build.sh only links it to show the host code links for AArch64.
"""
import argparse
import pathlib
import re


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()

    root = pathlib.Path(args.source)
    output = pathlib.Path(args.output)
    names = set()
    defined = set()
    definition = re.compile(
        r"(?m)^[ \t]*(?:static[ \t]+)?void[ \t]+(sub_[0-9A-Fa-f]{8})[ \t]*\([ \t]*void[ \t]*\)\s*\{"
    )
    for path in root.rglob("*"):
        if not path.is_file() or path.suffix not in {".c", ".h", ".cpp", ".hpp", ".cc"}:
            continue
        if any(part.startswith("gen") for part in path.relative_to(root).parts):
            continue
        source = path.read_text(encoding="utf-8", errors="ignore")
        names.update(re.findall(r"\bsub_[0-9A-Fa-f]{8}\b", source))
        defined.update(definition.findall(source))

    banner = "/* TEST ONLY: no-disc stand-in for the generated code. Never package or run it. */"
    header = [
        banner,
        "#ifndef RECOMP_FUNCS_H",
        "#define RECOMP_FUNCS_H",
        '#include "recomp_types.h"',
    ]
    header += [f"void {name}(void);" for name in sorted(names)]
    header += ["#endif", ""]
    output.mkdir(parents=True, exist_ok=True)
    (output / "recomp_funcs.h").write_text("\n".join(header), encoding="utf-8")

    stubs = sorted(names - defined)
    body = [
        banner,
        "#include <stddef.h>",
        "#include <stdint.h>",
        "typedef void (*recomp_func_t)(void);",
    ]
    body += [f"__attribute__((weak)) void {name}(void) {{}}" for name in stubs]
    body += [
        "void xbe_entry_point(void) {}",
        "int recomp_dispatch_init(void) { return 0; }",
        "size_t recomp_dispatch_flat_bytes(void) { return 0; }",
        "recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }",
        "",
    ]
    (output / "recomp_stub.c").write_text("\n".join(body), encoding="utf-8")
    print(f"compile stubs: {len(names)} lifted names, {len(stubs)} weak empty bodies (build tree only)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
