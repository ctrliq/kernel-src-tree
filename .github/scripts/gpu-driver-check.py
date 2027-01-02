#!/usr/bin/env python3
"""Will the prebuilt NVIDIA drivers CIQ ships still load on this kernel?

Compares the symbol versions each driver was built against with the Module.symvers
of the new kernel. Needs no GPU and no booted kernel. The kABI check does not cover
this: it only looks at symbols on the kABI list, and the drivers use others too.

  gpu-driver-check.py --symvers Module.symvers --kabi KABI_DIR --out report.md DRIVER.txt...

Exit status: 0 all drivers load, 1 blocked, 2 usage or input error.
"""
import argparse
import os
import re
import sys


def read_driver(path):
    with open(path) as f:
        rows = [line.split() for line in f if line.strip() and not line.startswith("#")]
    return {name: int(crc, 16) for crc, name in rows}


def read_symvers(path):
    with open(path) as f:
        return {p[1]: int(p[0], 16) for p in (line.split("\t") for line in f)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--symvers", required=True)
    ap.add_argument("--kabi", help="directory with one file per kABI-listed symbol")
    ap.add_argument("--out", help="also write the report here")
    ap.add_argument("drivers", nargs="+")
    a = ap.parse_args()

    have = read_symvers(a.symvers)
    kabi = set(os.listdir(a.kabi)) if a.kabi and os.path.isdir(a.kabi) else None
    if not have:
        ap.error(f"no symbols in {a.symvers}")
    rows, details = [], []
    for path in a.drivers:
        need = read_driver(path)
        if not need:
            ap.error(f"no symbols in {path}")
        name = re.sub(r"^.*x86_64-|\.txt$", "", os.path.basename(path))
        bad = [(s, "removed" if s not in have else "changed") for s in sorted(need) if have.get(s) != need[s]]
        rows.append(f"| NVIDIA {name} | {len(need)} | " + (f"⛔ **BLOCKED**: {len(bad)} missing or changed |" if bad else "✅ Loads |"))
        for s, why in bad[:20]:
            note = "" if kabi is None else ", on the kABI list" if s in kabi else ", **not** on the kABI list"
            details.append(f"- NVIDIA {name}: `{s}` was {why}{note}")
        if len(bad) > 20:
            details.append(f"- NVIDIA {name}: and {len(bad) - 20} more")

    text = "### GPU driver check\n\n| Driver | Kernel symbols needed | Result |\n|---|---|---|\n" + "\n".join(rows) + "\n"
    if details:
        text += "\nThese drivers will not load on this kernel unless they are rebuilt:\n\n" + "\n".join(details) + "\n"
    print(text)
    if a.out:
        with open(a.out, "w") as f:
            f.write(text)
    return 1 if details else 0


if __name__ == "__main__":
    sys.exit(main())
