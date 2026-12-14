"""Streaming capture aggregation. Retain numeric columns and sparse Lua series."""
import csv
import heapq
import math
import re
from array import array
from collections import Counter, defaultdict
from contextlib import ExitStack

from cocosdbg_reader import header, iter_frames
from opportunities import Opportunities

SCHEMA = "cocosdbg-perf/1"
FLAGS = ("EVENT_DROPPED METHOD_LIMITED THREAD_LIMITED LINE_LIMITED LINE_CAPTURED "
         "STACK_DESYNC STATE_CONCURRENT INTERVAL_LIMITED FILE_IO_LIMITED METHOD_DICT_FULL "
         "METHOD_FRAME_FULL METHOD_STORAGE_FAILED METHOD_STACK_LIMITED METHOD_UNRESOLVED").split()
THRESHOLDS = {"33.33": 1000 / 30, "50": 50, "100": 100, "200": 200, "500": 500}
CORE = ("period_ms", "drawscene_ms", "cpu_ms", "script_ms", "c_ms", "wall_ms",
        "outside_ms", "hook_events", "mem_kb", "proc_ws_kb", "proc_private_kb")
STAGES = {"update_ms": "cc.Scheduler:update", "scene_ms": "cc.Scene:render",
          "submit_ms": "cc.Renderer:render", "read_ms": "FileUtilsWin32:getData"}
# Match file + symbol, never a particular line or session-local hash/PC.
DEFAULTS = {
    "characters": "SceneCharacter.run", "npcs": "SceneNpc.run",
    "map": "GameScene.loadSceneMap", "fly": "SceneCharacter.updateFlyMountDisplay",
    "summon": "SceneNpc.checkSummonState", "state": "SceneNpc.hasState",
    "node": "SceneCharacter.ensureFlyMountCloneRoot",
    "ai_create": "AIData.addAICharacter", "ai_queue": "AIData.updateAIAnimationPreload",
    "sync_preload": "SceneCharacter.preLoadCharacterResource",
    "outfit": "SceneCharacter.onGarmentDressed", "ride": "C.onRide",
    "entity": "C.createEntity", "action": "C.Action", "plist": "C.getAnimationByPlist",
    "merit": "PackageData.checkOfficialOperationRemind", "merit_show": "TitleData.getMeritShow",
    "merit_level": "TitleData.getCurrentMeritId", "merit_select": "TitleData.selectMerit",
    "recharge_old": "RechargeData.getPermanentChargeCfg",
    "recharge_cache": "RechargeData.permanentChargeCfg",
    "discount": "TimelimitGameData.hasRedDiscount", "red": "PracticeData.checkGfRedPoint",
    "panel": "UIManager.createPanel", "package": "HotReloader.loadPackage",
}


def symbol(name):
    plain = name.split("#", 1)[0]
    if plain.startswith("[C]:"):
        return "C." + plain[4:]
    match = re.search(r'([^/\\"]+)\.luac?"?\]?:(-?\d+):(?:Lua|main):(.+)$', plain)
    if match:
        return match[1] + "." + match[3]
    return plain


def writer(stack, path, fields):
    f = stack.enter_context(path.open("w", newline="", encoding="utf-8-sig"))
    w = csv.writer(f)
    w.writerow(fields)
    return w


def describe(values):
    if not values:
        return {}
    ordered = sorted(values)
    result = {"mean": math.fsum(values) / len(values), "max": ordered[-1]}
    for q in (50, 95, 99):
        result["p%d" % q] = ordered[math.ceil(len(values) * q / 100) - 1]
    return result


def tail(values, threshold, seconds):
    hits = [x for x in values if x > threshold]
    excess = math.fsum(x - threshold for x in hits)
    return dict(count=len(hits), pct=len(hits) * 100 / len(values),
                per_min=len(hits) * 60 / seconds, excess_ms=excess,
                excess_ms_per_min=excess * 60 / seconds)


def correlation(x, y):
    n = len(x)
    a, b = sum(x) / n, sum(y) / n
    den = (sum((v-a)**2 for v in x) * sum((v-b)**2 for v in y)) ** .5
    return sum((u-a)*(v-b) for u, v in zip(x, y)) / den if den else None


def anchor(seq, t, dt, paths, before, scene):
    return dict(seq=seq, t=t, ms=dt, paths=sorted(set(paths)), before=before, scene_ms=scene)


def watch_stats(expr, data, periods):
    calls, times, own, seq = data
    active = [t for c, t in zip(calls, times) if c or t]
    return dict(selector=expr, active=len(active), calls=sum(calls),
                slow50=sum(dt > 50 and bool(c or t) for dt, c, t in zip(periods, calls, times)),
                repeated=sum(c > 1 for c in calls), mean_calls=sum(calls)/len(times),
                self_ms=sum(own), total_ms=sum(times), per_frame=sum(times)/len(times),
                active_ms=describe(active), peak_seq=seq)


def collect(path, dest, watch, spike_ms=50., window=30., *, coverage=.9, low_ms=None, source_root=None):
    version, n = header(path)
    if not n:
        raise ValueError("录制没有帧")
    columns = {k: array("d") for k in (*CORE, *STAGES)}
    series = {k: [array("Q"), array("d"), array("d"), None] for k in watch}
    selectors = defaultdict(list)
    for key, expr in watch.items():
        selectors[expr].append(key)
    method_rows = {}
    opportunities = Opportunities()
    native = defaultdict(lambda: [0., 0, 0., 0])
    lines = defaultdict(lambda: [0., 0])
    name_cache = {}
    sequence = []
    times = array("d")
    spikes, anchors, gaps = [], [], []
    spike_count = 0
    before = dict.fromkeys(("50", "100", "200"), 0)
    flag_counts, stage_hits = Counter(), Counter()
    errors = dict(cpu=0., script=0., c=0.)
    line_count = event_count = 0
    first = prev = None
    ambiguous = set()
    matched = defaultdict(set)
    fields = ["seq", "time_s", "offset", "flags", *columns, "read_calls",
              "terrain_calls", "line_count", "event_count"]
    fields.extend(key + suffix for key in watch for suffix in ("_calls", "_incl_ms", "_self_ms"))
    with ExitStack() as stack:
        frames_csv = writer(stack, dest / "frames.csv", fields)
        spikes_csv = writer(stack, dest / "spikes.csv", fields + ["top_self", "top_incl", "paths"])
        paths_csv = writer(stack, dest / "io.csv", ["seq", "path", "calls", "total_ms", "max_ms"])
        for index, frame in enumerate(iter_frames(path, compact=True)):
            seq = frame["publish_sequence"]
            dt = frame["period_ms"]
            if first is None:
                first = frame["begin_s"]
            t = frame["begin_s"] - first
            if prev is not None and (seq != prev + 1 or t <= times[-1]):
                gaps.append(seq)
            prev = seq
            times.append(t)
            sequence.append(seq)
            flags = frame["flags"]
            for bit in range(flags.bit_length()):
                if flags & (1 << bit):
                    flag_counts[FLAGS[bit] if bit < len(FLAGS) else hex(1 << bit)] += 1

            per = {}
            script = c = 0.
            for name, kind, method_flags, own, incl, ms, mi, calls, _, _ in frame["lua_methods"]:
                if not math.isfinite(own + incl + ms + mi) or min(own, incl, ms, mi) < 0:
                    raise ValueError(f"帧 {seq} 的方法计时无效")
                entry = name_cache.get(name)
                if entry is None:
                    row = [kind, 0, 0, 0., 0., 0., 0., 0., 0., None, None]
                    method_rows[name] = row
                    keys = selectors.get(symbol(name), ())
                    for label in keys:
                        matched[label].add(name)
                        if len(matched[label]) > 1:
                            ambiguous.add(label)
                    samples = opportunities.method(name, kind, method_flags)
                    entry = name_cache[name] = (row, keys, samples)
                row, keys, samples = entry
                if samples is not None:
                    samples.add(index, calls, own, incl)
                row[1] += calls
                row[2] += 1
                row[3] += own
                row[4] += incl
                if ms > row[5]:
                    row[5] = ms
                if mi > row[6]:
                    row[6] = mi
                if own > row[7]:
                    row[7], row[9] = own, seq
                if incl > row[8]:
                    row[8], row[10] = incl, seq
                if kind == 2:
                    c += own
                else:
                    script += own
                for key in keys:
                    if key in per:
                        ambiguous.add(key)
                        a, b, d = per[key]
                        per[key] = a + calls, b + incl, d + own
                    else:
                        per[key] = calls, incl, own
            deviations = dict(cpu=abs(frame["cpu_ms"] - frame["script_ms"] - frame["c_ms"]),
                              script=abs(script - frame["script_ms"]), c=abs(c - frame["c_ms"]))
            for key, delta in deviations.items():
                errors[key] = max(errors[key], delta)
            opportunities.frame(index, frame, max(deviations.values()))

            cpp = {m["name"]: m for m in frame["cpp_methods"]}
            for name, m in cpp.items():
                rec = native[name]
                rec[0] += m["total_ms"]
                rec[1] += m["calls"]
                rec[2] = max(rec[2], m["max_ms"])
                rec[3] += int(m["calls"] > 0)
            for key, name in STAGES.items():
                frame[key] = cpp[name]["total_ms"] if name in cpp else 0.
                if name in cpp and cpp[name]["calls"]:
                    stage_hits[key] += 1
            for key in columns:
                columns[key].append(frame[key])
            for l in frame["lua_lines"]:
                rec = lines[l["source"], l["function_name"], l["line"]]
                rec[0] += l["line_ms"]
                rec[1] += l["samples"]
            line_count += len(frame["lua_lines"])
            event_count += len(frame["trace_events"])
            io = frame["file_io"]
            paths = [m["path"] for m in io]
            reads = cpp.get(STAGES["read_ms"], {}).get("calls", 0)
            for m in io:
                paths_csv.writerow([seq, m["path"], m["calls"], m["total_ms"], m["max_ms"]])
            terrain = sum(m["calls"] for m in io if "smterrain2/" in m["path"])
            if (per.get("map", (0,))[0] and paths and not flags & 0x3F62
                    and all(p and "<truncated>" not in p for p in paths)
                    and reads > 0 and reads == sum(m["calls"] for m in io)):
                anchors.append(anchor(seq, t, dt, paths, before.copy(), frame["scene_ms"]))
            for key in before:
                before[key] += int(dt > int(key))
            values = [seq, t, frame["offset"], flags, *(frame[k] for k in columns),
                      reads, terrain, len(frame["lua_lines"]), len(frame["trace_events"])]
            for key, series_row in series.items():
                item = per.get(key, (0, 0., 0.))
                values.extend(item)
                if item[1] > 0 and (series_row[3] is None or item[1] > series_row[1][series_row[3]]):
                    series_row[3] = index
                for col, v in zip(series_row, item):
                    col.append(v)
            frames_csv.writerow(values)
            if dt > spike_ms:
                spike_count += 1
                def top(field):
                    ranked = sorted(frame["lua_methods"], key=lambda m: -m[field])
                    return " / ".join(f"{symbol(m[0])} {m[field]:.2f}×{m[7]}" for m in ranked[:5])
                own, inc = top(3), top(4)
                spikes_csv.writerow(values + [own, inc, " | ".join(paths)])
                spike = dict(seq=seq, t=t, dt=dt, cpu=frame["cpu_ms"],
                                   update=frame["update_ms"], scene=frame["scene_ms"],
                                   submit=frame["submit_ms"], io=frame["read_ms"],
                                   top=own.split(" / ")[0], terrain=terrain)
                heapq.heappush(spikes, (dt, -index, spike))
                if len(spikes) > 25:
                    heapq.heappop(spikes)
        methods_csv = writer(stack, dest / "methods.csv", "name kind calls rows self_ms incl_ms max_call_self_ms max_call_incl_ms max_frame_self_ms max_frame_incl_ms self_seq incl_seq".split())
        ranked = sorted(method_rows.items(), key=lambda it: -it[1][3])
        for name, row in ranked:
            methods_csv.writerow([name, *row])
        cpp_csv = writer(stack, dest / "cpp.csv", "name total_ms calls max_call_ms active_frames".split())
        for name, row in sorted(native.items(), key=lambda it: -it[1][0]):
            cpp_csv.writerow([name, *row])
        line_csv = writer(stack, dest / "lines.csv", "source function line estimated_ms samples".split())
        for key, row in sorted(lines.items(), key=lambda it: (-it[1][0], -it[1][1])):
            line_csv.writerow([*key, *row])

    periods = columns["period_ms"]
    seconds = math.fsum(periods) / 1000
    if not seconds:
        raise ValueError("录制中没有有效帧间隔")
    for data in series.values():
        if data[3] is not None:
            data[3] = sequence[data[3]]
    segments = []
    start = 0
    for stop in range(1, n + 1):
        if stop < n and times[stop] // window == times[start] // window:
            continue
        group = periods[start:stop]
        segments.append(dict(start=times[start], first=sequence[start], last=sequence[stop-1],
                             frames=len(group), p95=describe(group)["p95"], mean=sum(group)/len(group),
                             slow=sum(x > 50 for x in group),
                             **{k: sum(columns[k][start:stop])/len(group)
                                for k in ("cpu_ms", "update_ms", "scene_ms")}))
        start = stop
    with (dest / "windows.csv").open("w", newline="", encoding="utf-8-sig") as f:
        out = csv.DictWriter(f, fieldnames=list(segments[0]))
        out.writeheader()
        out.writerows(segments)
    if "map" in ambiguous:
        anchors.clear()
    return dict(schema=SCHEMA, capture=path.name, size=path.stat().st_size, version=version,
                optimization=opportunities.finish(dest, sequence, times, columns, coverage, low_ms, source_root),
                n=n, seconds=seconds, fps=n/seconds, span_s=times[-1]+periods[-1]/1000,
                discontinuities=len(gaps), gap_examples=gaps[:10], flags=dict(flag_counts),
                errors=errors, lines=line_count, events=event_count, stages=dict(stage_hits),
                zero_period=periods.count(0), stats={k: describe(v) for k, v in columns.items()},
                correlations={k: correlation(periods, columns[k]) for k in ("cpu_ms", *STAGES)},
                tail={k: tail(periods, v, seconds) for k, v in THRESHOLDS.items()},
                buckets=[sum(x < 16.7 for x in periods), sum(16.7 <= x < 20 for x in periods),
                         sum(20 <= x <= 1000 / 30 for x in periods), sum(x > 1000 / 30 for x in periods)],
                watch={k: watch_stats(watch[k], data, periods) for k, data in series.items()},
                ambiguous=sorted(ambiguous), anchors=anchors, window=window, segments=segments,
                top=ranked[:20], spike_ms=spike_ms, spike_count=spike_count,
                peaks=sorted((item[2] for item in spikes), key=lambda s: s["t"]))
