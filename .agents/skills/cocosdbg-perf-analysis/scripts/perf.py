"""Offline entry point for CCDBREC1 recordings. Python 3.9+, standard library."""
import argparse
import csv
import json
import math
import re
import sys
import tempfile
from collections import Counter
from pathlib import Path

from capture_metrics import DEFAULTS, SCHEMA, collect, symbol
from opportunities import BAD_METHODS, SEVERE_MS
from cocosdbg_reader import (EVENT_CALL, EVENT_RETURN, EVENT_TAIL_RETURN, header,
                            iter_frames, read_at)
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


def analyze(path, out=None, extra=(), spike=50., window=30., *, coverage=.9, low_ms=None, source_root=None):
    if not 0 < coverage <= 1:
        raise ValueError("--coverage 取值范围为 (0, 1]")
    if low_ms is not None and not 0 < low_ms <= SEVERE_MS:
        raise ValueError("--low-ms 取值范围为 (0, 200]，超过 200 ms 的帧始终单列")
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
        d = collect(path, tmp, watch, spike, window, coverage=coverage, low_ms=low_ms,
                    source_root=source_root)
        if (initial.st_size, initial.st_mtime_ns) != (d["size"], path.stat().st_mtime_ns):
            raise ValueError("录制在分析期间发生变化")
        d["mtime_ns"] = initial.st_mtime_ns
        d["custom_watch"] = [k for k in watch if k not in DEFAULTS]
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


def frame_callers(frame, names):
    """Only attribute CALL pairs directly observed in the same continuous event run."""
    parents = Counter()
    if frame["flags"] & (BAD_METHODS | 1):
        return parents
    stacks = {}
    prev = None
    for e in frame["trace_events"]:
        if prev is not None and e["event_sequence"] != prev + 1:
            stacks.clear()
        prev = e["event_sequence"]
        if not e["frame_sequence"] or e["frame_sequence"] != frame["lua_frame_index"]:
            stacks.clear()
            continue
        stack = stacks.setdefault((e["os_thread_id"], e["lua_thread_id"]), [])
        depth, name = e["depth"], e["method_name"]
        if e["type"] == EVENT_CALL and depth > 0 and name:
            if stack and stack[-1][0] != depth - 1:
                stack.clear()
            if stack and name in names:
                parents[name, stack[-1][1]] += 1
            stack.append((depth, name))
        elif (e["type"] in (EVENT_RETURN, EVENT_TAIL_RETURN) and stack
              and stack[-1] == (depth + 1, name)):
            stack.pop()
        else:
            stack.clear()
    return parents


def inspect_methods(frame, methods):
    names = set()
    for selector in methods:
        matches = [r for r in frame["lua_methods"]
                   if selector in (r["name"], symbol(r["name"]))]
        if not matches:
            print(f"  未观测到 {selector}")
        for r in matches:
            names.add(r["name"])
            print(f"  self={r['self_ms']:.4f} incl={r['incl_ms']:.4f} ms "
                  f"calls={r['started']} active_end={r['active']}  {r['name']}")
    lines = [r for r in frame["lua_lines"] if r["function_name"] in names]
    for r in sorted(lines, key=lambda r: (-r["line_ms"], -r["samples"]))[:10]:
        print(f"  line={r['line']} samples={r['samples']} estimated={r['line_ms']:.4f} ms  {r['function_name']}")
    callers = frame_callers(frame, names)
    for (child, parent), count in callers.most_common(10):
        print(f"  observed calls={count}  {child} <- {parent}")
    if not callers:
        print("  无可核对的帧内直接调用方")


def inspect(path, seqs, index, methods=()):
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
        if methods:
            inspect_methods(f, methods)
            continue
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
    a.add_argument("--spike-ms", type=positive, default=50., help="仅控制旧版 spikes.csv 阈值")
    a.add_argument("--low-ms", type=positive, help="固定 low 帧阈值，默认按邻近帧节奏自动判断")
    a.add_argument("--coverage", type=positive, default=.9, help="常驻 Lua 调用覆盖率，默认 0.9")
    a.add_argument("--source-root", type=Path, help="解密后的源码根目录，包含 src 和 res")
    a.add_argument("--window", type=positive, default=30., help="分段长度（秒）")
    b = cmds.add_parser("compare", help="比较两份原始录制、基线目录、summary.json 或旧版报告")
    b.add_argument("before")
    b.add_argument("after")
    b.add_argument("--out", type=Path)
    c = cmds.add_parser("inspect", help="按 publish_sequence 复查慢帧")
    c.add_argument("capture")
    c.add_argument("seq", nargs="+", type=int)
    c.add_argument("--index", type=Path)
    c.add_argument("--method", action="append", default=[], help="File.method 或完整符号，可重复指定")
    args = p.parse_args()
    try:
        if args.cmd == "analyze":
            analyze(resolve(args.capture), args.out, args.watch, args.spike_ms, args.window,
                    coverage=args.coverage, low_ms=args.low_ms, source_root=args.source_root)
        elif args.cmd == "inspect":
            path = resolve(args.capture)
            inspect(path, args.seq, args.index or OUTPUT/path.stem, args.method)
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
