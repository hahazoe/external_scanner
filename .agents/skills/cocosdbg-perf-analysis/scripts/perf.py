"""Offline entry point for CCDBREC1 recordings. Python 3.9+, standard library."""
import argparse
import csv
import json
import math
import re
import sys
import tempfile
from pathlib import Path

from capture_metrics import DEFAULTS, SCHEMA, collect
from cocosdbg_reader import header, iter_frames, read_at
from compare_runs import compare, legacy
from reports import comparison, single

ROOT = Path(__file__).resolve().parents[4]
OUTPUT = ROOT / "build/generated/perf"


def resolve(name):
    p = Path(name)
    for f in (p, ROOT/"build"/p, ROOT/"build/generated"/p, OUTPUT/p):
        if f.exists():
            return f
        if not f.suffix and f.with_suffix(".cocosdbg").is_file():
            return f.with_suffix(".cocosdbg")
    raise ValueError(f"未找到 {name}")


def save(path, report):
    path.write_text(json.dumps(report, ensure_ascii=False, allow_nan=False, indent=2) + "\n",
                    encoding="utf-8")


def publish(tmp, dest, marker):
    dest.mkdir(parents=True, exist_ok=True)
    for item in sorted(tmp.iterdir(), key=lambda p: p.name == marker):
        item.replace(dest/item.name)


def analyze(path, out=None, extra=(), spike=50., window=30.):
    watch = DEFAULTS.copy()
    for pair in extra:
        key, _, expr = pair.partition("=")
        if (not re.fullmatch("[a-zA-Z][a-zA-Z0-9_]*", key) or not expr or key in watch
                or key in ("read", "terrain")):
            raise ValueError(f"关注项需使用唯一标签，格式为 label=File.method，收到 {pair}")
        watch[key] = expr
    dest = out or OUTPUT/path.stem
    dest.parent.mkdir(parents=True, exist_ok=True)
    initial = path.stat()
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        tmp = Path(tmp)
        d = collect(path, tmp, watch, spike, window)
        if (initial.st_size, initial.st_mtime_ns) != (d["size"], path.stat().st_mtime_ns):
            raise ValueError("录制在分析期间发生变化")
        d["mtime_ns"] = initial.st_mtime_ns
        save(tmp/"summary.json", d)
        (tmp/"report.md").write_text(single(d), encoding="utf-8")
        publish(tmp, dest, "summary.json")
    print(dest/"report.md")
    return d


def load(path):
    if path.is_dir():
        path = path/"summary.json"
    if path.suffix.lower() == ".txt":
        return legacy(path)
    if path.suffix.lower() == ".cocosdbg":
        return analyze(path)
    d = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(d, dict) or d.get("schema") != SCHEMA:
        raise ValueError(f"无法识别的基线 {path}")
    return d


def inspect(path, seqs, index):
    wanted = set(seqs)
    found = {}
    if (index/"summary.json").is_file() and (index/"frames.csv").is_file():
        d = load(index)
        if (d["capture"], d["size"], d["mtime_ns"]) != (path.name, path.stat().st_size, path.stat().st_mtime_ns):
            raise ValueError("帧索引与录制不匹配，请重新执行 analyze")
        version, _ = header(path)
        with path.open("rb") as f, (index/"frames.csv").open(encoding="utf-8-sig", newline="") as src:
            for row in csv.DictReader(src):
                seq = int(row["seq"])
                if seq in wanted:
                    frame = read_at(f, version, int(row["offset"]))
                    if frame["publish_sequence"] != seq or seq in found:
                        raise ValueError("帧索引错误或帧号重复")
                    found[seq] = frame
    else:
        for frame in iter_frames(path):
            seq = frame["publish_sequence"]
            if seq in wanted:
                if seq in found:
                    raise ValueError(f"重复帧号 {seq}")
                found[seq] = frame
    if wanted - found.keys():
        raise ValueError(f"缺少帧 {sorted(wanted - found.keys())}")
    for seq in seqs:
        f = found[seq]
        print(f"seq={seq} period={f['period_ms']:.3f} body={f['drawscene_ms']:.3f} "
              f"cpu={f['cpu_ms']:.3f} flags={f['flags']:#x}")
        for key in ("self_ms", "incl_ms"):
            print(key)
            for row in sorted(f["lua_methods"], key=lambda m: -m[key])[:12]:
                print(f"  {row[key]:9.4f} ms calls={row['started']}  {row['name']}")
        for row in f["cpp_methods"] + f["file_io"]:
            if row["calls"]:
                print(f"  {row['total_ms']:9.4f} ms calls={row['calls']}  {row.get('name') or row.get('path')}")


def positive(s):
    v = float(s)
    if not math.isfinite(v) or v <= 0:
        raise argparse.ArgumentTypeError("必须为有限正数")
    return v


def main():
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")
    p = argparse.ArgumentParser(description=__doc__)
    cmds = p.add_subparsers(dest="cmd", required=True)
    a = cmds.add_parser("analyze", help="单次扫描生成报告、明细及复测基线")
    a.add_argument("capture")
    a.add_argument("--out", type=Path)
    a.add_argument("--watch", action="append", default=[], metavar="label=File.method")
    a.add_argument("--spike-ms", type=positive, default=50.)
    a.add_argument("--window", type=positive, default=30., help="分段长度（秒）")
    b = cmds.add_parser("compare", help="比较两份原始录制、基线目录、summary.json 或旧版报告")
    b.add_argument("before")
    b.add_argument("after")
    b.add_argument("--out", type=Path)
    c = cmds.add_parser("inspect", help="按 publish_sequence 复查慢帧")
    c.add_argument("capture")
    c.add_argument("seq", nargs="+", type=int)
    c.add_argument("--index", type=Path)
    args = p.parse_args()
    try:
        if args.cmd == "analyze":
            analyze(resolve(args.capture), args.out, args.watch, args.spike_ms, args.window)
        elif args.cmd == "inspect":
            path = resolve(args.capture)
            inspect(path, args.seq, args.index or OUTPUT/path.stem)
        else:
            x, y = resolve(args.before), resolve(args.after)
            if x != y and x.stem == y.stem and x.suffix == y.suffix == ".cocosdbg":
                raise ValueError("同名录制请先用 analyze --out 分别建基线，再比较目录")
            left, right = load(x), load(y)
            dest = args.out or OUTPUT/(Path(left["capture"]).stem + "_vs_" + Path(right["capture"]).stem)
            dest.parent.mkdir(parents=True, exist_ok=True)
            report = compare(left, right)
            report.update(before=left["capture"], after=right["capture"])
            with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
                tmp = Path(tmp)
                save(tmp/"comparison.json", report)
                (tmp/"comparison.md").write_text(comparison(left, right, report), encoding="utf-8")
                publish(tmp, dest, "comparison.json")
            print(dest/"comparison.md")
    except (OSError, ValueError, KeyError, TypeError, csv.Error) as exc:
        p.error(str(exc))


if __name__ == "__main__":
    main()
