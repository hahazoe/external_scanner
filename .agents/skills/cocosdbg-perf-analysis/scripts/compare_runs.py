"""Baseline import and conservative route matching. No raw files required."""
import csv
import math
import re
from collections import Counter

from capture_metrics import DEFAULTS, anchor, symbol, tail


def legacy(path):
    text = path.read_text(encoding="utf-8-sig")

    def get(pattern):
        m = re.search(pattern, text, re.M)
        if not m:
            raise ValueError(f"旧版报告缺少字段 {pattern}")
        return m[1]

    n = int(get(r"^parsed frames: (\d+)"))
    seconds = float(get(r"^total recorded time: ([\d.]+) s"))
    if not n or seconds <= 0:
        raise ValueError("旧录制时长或帧数无效")
    stats = {}
    for src, dst in zip("frame_period drawscene_body lua_cpu lua_script_self lua_c_self".split(),
                        "period_ms drawscene_ms cpu_ms script_ms c_ms".split()):
        line = get("^" + src + r"\s*:\s*(avg=.*)$")
        stats[dst] = dict(zip(("mean", "p50", "p95", "p99", "max"),
                              map(float, re.findall(r"=([\d.]+)", line))))
        if len(stats[dst]) != 5:
            raise ValueError(f"旧版 {src} 分布不完整")
    result = dict(capture=get("^capture: (.+)$"), n=n, seconds=seconds, fps=n/seconds,
                  stats=stats, tail={}, watch={}, anchors=[], legacy=True, warnings=[])
    # A method may appear on multiple leaderboards. Never add those rows together.
    identities = {}
    ambiguous = set()
    for line in text.splitlines():
        fields = line.split(None, 7)
        cfields = line.split(None, 5)
        peak = re.match(r"\s*max_self=[\d.]+\s+total_self=([\d.]+)\s+started=(\d+)\s+\[\w+\]\s+(.+)", line)
        if len(fields) == 8 and fields[0] in ("Lua", "main") and fields[4].isdigit():
            _, own, incl, _, calls, _, active, name = fields
        elif len(cfields) == 6 and cfields[5].startswith("[C]:") and cfields[3].isdigit():
            own, incl, _, calls, active, name = cfields
        elif peak:
            own, calls, name = peak.groups()
            incl = active = None
        else:
            continue
        expr = symbol(name)
        if expr not in DEFAULTS.values():
            continue
        if identities.setdefault(expr, name) != name:
            ambiguous.add(expr)
            continue
        item = result["watch"].setdefault(expr, dict(selector=expr, calls=int(calls), self_ms=float(own)))
        if incl is not None:
            item.update(per_frame=float(incl)/n, active=int(active))
    for expr in ambiguous:
        result["watch"].pop(expr, None)
        result["warnings"].append(f"旧榜存在同名符号 {expr}，跳过该方法")
    file = path.with_name(re.sub(r"_(analyze|report)$", "", path.stem) + "_spikes.csv")
    if not file.is_file():
        result["warnings"].append("缺少配套慢帧表，跳过慢帧和路线对比")
        return result

    # Only use a complete, chronological >50 ms export consistent with the text.
    try:
        with file.open(encoding="utf-8-sig", newline="") as src:
            rows = list(csv.DictReader(src))
        durations = [float(row["帧间隔ms"]) for row in rows]
        expected = int(get(r"^\s*50-100\s+(\d+) frames")) + int(get(r"^\s*>100\s+(\d+) frames"))
        if (len(rows) != expected or any(x <= 50 or not math.isfinite(x) for x in durations)
                or (rows and abs(max(durations) - stats["period_ms"]["max"]) > .002)
                or sum(x > 100 for x in durations) != int(get(r"^\s*>100\s+(\d+) frames"))):
            raise ValueError("与文本分桶或峰值不匹配")
        before = dict.fromkeys(("50", "100", "200"), 0)
        anchors = []
        last_seq, last_t = -1, -1
        for row, dt in zip(rows, durations):
            seq, t = int(row["帧号"]), float(row["相对秒"])
            if seq <= last_seq or not last_t < t <= seconds:
                raise ValueError("时序无效")
            last_seq, last_t = seq, t
            paths = row.get("读取路径列表", "")
            if ("C.loadSceneMap=" in row.get("主要独占方法与耗时ms及次数", "")
                    and paths and "<truncated>" not in paths
                    and len(paths.split(" | ")) == int(row["getData次数"]) < 64):
                anchors.append(anchor(seq, t, dt, paths.split(" | "), before.copy(),
                                      float(row["Scene渲染ms"])))
            for key in before:
                before[key] += int(dt > int(key))
        result["anchors"] = anchors
        for key in ("50", "100", "200", "500"):
            metrics = tail(durations, int(key), seconds) if durations else dict(
                count=0, per_min=0., excess_ms=0., excess_ms_per_min=0.)
            metrics["pct"] = 100 * metrics["count"] / n
            result["tail"][key] = metrics
    except (KeyError, TypeError, ValueError, csv.Error) as exc:
        result["warnings"].append(f"旧慢帧表校验未通过，跳过相关对比（{exc}）")
    return result


def interval(a, b):
    seconds, n = b["t"] - a["t"], b["seq"] - a["seq"]
    counts = {k: b["before"][k] - v for k, v in a["before"].items()}
    return dict(start=a["seq"], stop=b["seq"], seconds=seconds, n=n, fps=n/seconds,
                counts=counts, per_min={k: v * 60 / seconds for k, v in counts.items()})


def align(left, right):
    if any(r.get("discontinuities") or r.get("zero_period") for r in (left, right)):
        return [], "帧号或时间异常"
    def keys(r):
        return [tuple(a["paths"]) for a in r["anchors"]]
    x, y = keys(left), keys(right)
    common = set(x) & set(y)
    if len(common) < 2:
        return [], "共同的完整地图路径组少于两组"
    cx, cy = Counter(x), Counter(y)
    if any(cx[k] != 1 or cy[k] != 1 for k in common):
        return [], "共同地图路径重复，无法唯一配对"
    def span(keys):
        hits = [i for i, k in enumerate(keys) if k in common]
        return hits[0], hits[-1]
    i, j = span(x)
    u, v = span(y)
    if x[i:j+1] != y[u:v+1]:
        return [], "区间内地图事件数量或顺序不同"
    left_events, right_events = left["anchors"][i:j+1], right["anchors"][u:v+1]
    pairs = [(0, j-i)]
    if j-i > 1:
        pairs.extend((k, k+1) for k in range(j-i))
    groups = []
    for start, stop in pairs:
        a, b = [interval(r[start], r[stop]) for r in (left_events, right_events)]
        if abs(b["seconds"]/a["seconds"] - 1) > .10:
            return [], "对应区间时长相差超过 10%"
        groups.append(dict(before=a, after=b, start_paths=len(left_events[start]["paths"]),
                           stop_paths=len(left_events[stop]["paths"])))
    return groups, ""


def shortlist(run, section):
    """Drop ambiguous pairs and never fill a missing candidate with zero."""
    result = {}
    for r in run["optimization"][section]:
        name = symbol(r["name"])
        path = r["source"].get("path")
        if not path or name.endswith((".?", ".<anonymous>")):
            continue
        key = (path, name)
        value = (r["sum_delta_ms"] * 60 / run["seconds"] if section == "spikes"
                 else r["self_per_frame_ms"])
        result[key] = None if key in result else value
    return result


def compare(left, right):
    groups, reason = align(left, right)
    rows = []

    def add(label, a, b):
        rows.append(dict(label=label, before=a, after=b,
                         change_pct=100*(b/a-1) if a and b is not None else None))

    add("FPS", left["fps"], right["fps"])
    if "optimization" in left and "optimization" in right:
        x, y = left["optimization"], right["optimization"]
        if x["low_ms"] == y["low_ms"]:
            for key, title in (("low_count", "low 帧/分"), ("episodes", "连续 low 段/分")):
                add(title, x[key] * 60 / left["seconds"], y[key] * 60 / right["seconds"])
            if x["coverage"] == y["coverage"]:
                for section, label in (("steady", "普通帧独占 ms/帧"), ("spikes", "low 独占增量 ms/分")):
                    before, after = shortlist(left, section), shortlist(right, section)
                    for key, v in before.items():
                        if v is not None and after.get(key) is not None:
                            add(f"{key[1]} {label}", v, after[key])
    for key, label in [("period_ms", "帧间隔"), ("drawscene_ms", "帧体"), ("cpu_ms", "Lua CPU"),
                       ("script_ms", "脚本独占"), ("c_ms", "C 独占")]:
        for field in (("mean", "p50", "p95", "p99", "max") if key == "period_ms" else ("mean", "p95")):
            add(f"{label} {field} ms", left["stats"][key][field], right["stats"][key][field])
    for threshold in ("33.33", "50", "100", "200", "500"):
        for field, name in [("count", "帧"), ("per_min", "帧/分"), ("excess_ms_per_min", "超额 ms/分")]:
            add(f">{threshold} ms {name}", *(r["tail"].get(threshold, {}).get(field) for r in (left, right)))
    def indexed(r):
        return {w["selector"]: w for w in r["watch"].values() if w.get("active") or w["calls"]}
    old, new = indexed(left), indexed(right)
    observations = [dict(selector=k, before=old.get(k), after=new.get(k)) for k in sorted(old.keys() | new.keys())]
    return dict(metrics=rows, observations=observations, intervals=groups, reason=reason)
