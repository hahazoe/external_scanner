"""Legacy CLI. Correlation and spike detail with overlapping stage timings."""
import argparse
from array import array
from pathlib import Path

from capture_metrics import STAGES, correlation
from cocosdbg_reader import iter_frames


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("capture", type=Path)
    p.add_argument("out", type=Path, nargs="?")
    p.add_argument("threshold", type=float, nargs="?", default=20.)
    args = p.parse_args()
    dest = args.out or args.capture.with_name(args.capture.stem + "_spikes.txt")
    if dest.resolve() == args.capture.resolve():
        p.error("output must differ from input")
    fields = ["period_ms", "drawscene_ms", "cpu_ms", *STAGES]
    data = {k: array("d") for k in fields}
    hits = 0
    with dest.open("w", encoding="utf-8") as out:
        print("Stage timings overlap. Zero can mean unavailable.", file=out)
        print("seq t(s)", *fields, "flags", file=out)
        for i, f in enumerate(iter_frames(args.capture)):
            if not i:
                start = f["begin_s"]
            native = {m["name"]: m["total_ms"] for m in f["cpp_methods"]}
            for k, name in STAGES.items():
                f[k] = native.get(name, 0.)
            for k in fields:
                data[k].append(f[k])
            if f["drawscene_ms"] < args.threshold:
                continue
            hits += 1
            print(f["publish_sequence"], round(f["begin_s"]-start, 4),
                  *(round(f[k], 4) for k in fields), hex(f["flags"]), file=out)
            for m in sorted(f["cpp_methods"], key=lambda m: -m["total_ms"]):
                if m["calls"]:
                    print("  cpp", m["total_ms"], m["calls"], m["name"], file=out)
            for m in sorted(f["lua_methods"], key=lambda m: -m["self_ms"])[:15]:
                print("  self/incl", m["self_ms"], m["incl_ms"], m["started"], m["name"], file=out)
        periods = data["period_ms"]
        print(f"frames={len(periods)} body>={args.threshold} ms hits={hits}", file=out)
        if periods:
            for k in fields[1:]:
                print(k, "mean", sum(data[k])/len(periods), "r(period)", correlation(periods, data[k]), file=out)
    print("report written:", dest)


if __name__ == "__main__":
    main()
