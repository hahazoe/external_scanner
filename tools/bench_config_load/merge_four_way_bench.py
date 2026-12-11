# Merge four probe logs into bench_four_way_load.txt comparison table.
# Usage: merge_four_way_bench.py log1 log2 log3 log4 out

from __future__ import print_function
import sys
from collections import OrderedDict

CATS = ["tbx", "xml", "Config", "ProtoLua", "ProtoMsg", "GRAND"]
ARM_NAMES = [
    "1_LJ_source",
    "2_LJ_bytecode",
    "3_official_source",
    "4_official_lnum_bc",
]


def parse_avg(path):
    """Return {cat: (load_ms, err_tot, n)} from AVG TSV lines."""
    out = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if not line.startswith("AVG\t"):
                continue
            parts = line.rstrip("\n").split("\t")
            # AVG label cat n load_ms err bytes
            if len(parts) < 6:
                continue
            cat = parts[2]
            n = parts[3]
            load_ms = float(parts[4])
            err = int(parts[5])
            n_val = None if n == "-" else int(n)
            out[cat] = (load_ms, err, n_val)
    return out


def main():
    if len(sys.argv) != 6:
        print("usage: merge_four_way_bench.py log1 log2 log3 log4 out", file=sys.stderr)
        return 2
    logs = sys.argv[1:5]
    out_path = sys.argv[5]
    arms = []
    for p in logs:
        arms.append(parse_avg(p))

    lines = []
    lines.append("=== Four-way load-only bench (luaL_loadbuffer, avg 3 runs) ===")
    lines.append("")
    lines.append("Arms:")
    lines.append("  1  LuaJIT int64 + lua source")
    lines.append("  2  LuaJIT int64 + LuaJIT bytecode (\\x1bLJ)")
    lines.append("  3  official LNUM int64 + lua source")
    lines.append("  4  official LNUM int64 + LNUM bytecode (\\x1bLua ... 08 08)")
    lines.append("")
    lines.append("DLL A: LuaJIT/src/liblua.dll")
    lines.append("DLL B: E:/YZST_bc_backup/liblua.dll.game_official.bak")
    lines.append("")

    # Main table: load_ms
    header = "%-10s" % "cat"
    for name in ARM_NAMES:
        header += " %14s" % name
    lines.append(header)
    lines.append("-" * len(header))

    for cat in CATS:
        row = "%-10s" % cat
        for arm in arms:
            if cat not in arm:
                row += " %14s" % "MISSING"
                continue
            ms, err, _n = arm[cat]
            cell = "%.2f" % ms
            if err:
                cell += "/ERR%d" % err
            row += " %14s" % cell
        lines.append(row)

    lines.append("")
    lines.append("Relative to arm4 (official + LNUM bytecode), load_ms ratio:")
    header2 = "%-10s" % "cat"
    for name in ARM_NAMES:
        header2 += " %14s" % name
    lines.append(header2)
    lines.append("-" * len(header2))
    for cat in CATS:
        row = "%-10s" % cat
        base = arms[3].get(cat)
        base_ms = base[0] if base else None
        for arm in arms:
            if cat not in arm or not base_ms or base_ms <= 0:
                row += " %14s" % "-"
                continue
            ms, err, _n = arm[cat]
            if err:
                row += " %14s" % "FAIL"
            else:
                row += " %14.2fx" % (ms / base_ms)
        lines.append(row)

    lines.append("")
    lines.append("Pairwise (GRAND):")
    g = []
    for arm in arms:
        if "GRAND" not in arm:
            g.append(None)
        else:
            g.append(arm["GRAND"][0])
    if all(x is not None for x in g):
        lines.append("  arm1 / arm3 (LJ src vs official src)     = %.2fx" % (g[0] / g[2] if g[2] else 0))
        lines.append("  arm2 / arm1 (LJ bc vs LJ src)            = %.2fx" % (g[1] / g[0] if g[0] else 0))
        lines.append("  arm4 / arm3 (LNUM bc vs official src)    = %.2fx" % (g[3] / g[2] if g[2] else 0))
        lines.append("  arm2 / arm4 (LJ bc vs LNUM bc)           = %.2fx" % (g[1] / g[3] if g[3] else 0))

    lines.append("")
    lines.append("File counts (n) / err_tot over 3 runs:")
    for i, arm in enumerate(arms):
        bits = []
        for cat in CATS:
            if cat not in arm:
                bits.append("%s=?" % cat)
                continue
            ms, err, n = arm[cat]
            bits.append("%s:n=%s,err=%d" % (cat, "-" if n is None else str(n), err))
        lines.append("  arm%d: %s" % (i + 1, " | ".join(bits)))

    lines.append("")
    lines.append("Per-arm raw logs:")
    for i, p in enumerate(logs):
        lines.append("  arm%d: %s" % (i + 1, p))

    text = "\n".join(lines) + "\n"
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
