"""Lua optimization candidates. Keep sparse numeric series, not frame dictionaries."""
import csv
from array import array
from collections import Counter, defaultdict
from statistics import median

from lua_source import SourceMap

SEVERE_MS = 200.
RADIUS = 60
MIN_CONTROLS = 3
# Method/thread limits, stack desync, concurrent state, method loss reasons.
BAD_METHODS = 0x3E66


class Samples:
    """One series per full recorded Lua symbol. Merge duplicate rows within a frame."""
    def __init__(self):
        self.frames = array("I")
        self.calls = array("Q")
        self.own = array("f")
        self.incl = array("f")

    def add(self, i, calls, own, incl):
        if self.frames and self.frames[-1] == i:
            self.calls[-1] += calls
            self.own[-1] += own
            self.incl[-1] += incl
        else:
            self.frames.append(i)
            self.calls.append(calls)
            self.own.append(own)
            self.incl.append(incl)


def neighborhoods(seq, times, periods):
    """Never borrow controls across a sequence gap, invalid clock or zero interval."""
    start = 0
    for stop in range(1, len(seq) + 1):
        if (stop < len(seq) and seq[stop] == seq[stop-1] + 1 and times[stop] > times[stop-1]
                and periods[stop] and periods[stop-1]):
            continue
        for i in range(start, stop):
            yield max(start, i-RADIUS), min(stop, i+RADIUS+1)
        start = stop


def classify(seq, times, cols, modes, low_ms):
    periods = cols["period_ms"]
    low = {}
    for i, (a, b) in enumerate(neighborhoods(seq, times, periods)):
        if not periods[i]:
            continue
        threshold = low_ms
        if threshold is None:
            near = periods[a:i] + periods[i+1:b]
            threshold = min(SEVERE_MS, 1.5 * median(near)) if near else SEVERE_MS
        if periods[i] > threshold or periods[i] > SEVERE_MS:
            low[i] = dict(seq=seq[i], time_s=times[i], period_ms=periods[i],
                          threshold_ms=threshold, severe=periods[i] > SEVERE_MS,
                          body_ms=cols["drawscene_ms"][i], script_ms=cols["script_ms"][i])
    controls = {}
    episode = 0
    for i, (a, b) in enumerate(neighborhoods(seq, times, periods)):
        if i not in low:
            continue
        if i == a or i-1 not in low:
            episode += 1
        row = low[i]
        row["episode"] = episode
        peers = []
        for side in (range(i-1, a-1, -1), range(i+1, b)):
            usable = [j for j in side if j not in low and (modes[i] < 0 or modes[j] == modes[i])
                      and periods[j] <= row["threshold_ms"]]
            peers.extend(usable[:8])
        row["controls"] = " ".join(str(seq[j]) for j in sorted(peers))
        row.update(period_delta_ms=None, body_delta_ms=None, script_delta_ms=None,
                   reason="", lua="", entry="", native="")
        if len(peers) < MIN_CONTROLS:
            row["reason"] = "普通帧不足"
        else:
            for label, metric in (("period", "period"), ("body", "drawscene"), ("script", "script")):
                values = cols[metric + "_ms"]
                row[label + "_delta_ms"] = values[i] - median(values[j] for j in peers)
            controls[i] = peers
            if modes[i] < 0:
                row["reason"] = "方法缺失或记账异常"
                row["script_delta_ms"] = None
            elif row["body_delta_ms"] < 1:
                row["reason"] = "帧体未明显增加"
            elif row["script_delta_ms"] < .2:
                row["reason"] = "脚本独占未明显增加"
    return low, controls


def steady_row(name, s, normal, count, modes, coverage, seq):
    n = len(seq)
    if len(s.frames) < n * coverage or not count:
        return None
    started = sum(c > 0 and modes[i] >= 0 for i, c in zip(s.frames, s.calls))
    if started < n * coverage:
        return None
    values = [(i, c, t) for i, c, t in zip(s.frames, s.calls, s.own) if normal[i]]
    # An absent symbol in a complete ordinary frame contributes zero.
    times = [t for _, _, t in values] + [0.] * (count - len(values))
    cost = sum(times)
    if not cost:
        return None
    calls = sum(c for _, c, _ in values)
    mid = median(times)
    example = min((v for v in values if v[1]), key=lambda v: abs(v[2] - mid), default=None)
    if not example:
        return None
    return dict(name=name, started_frames=started, coverage_pct=100*started/n,
                calls_per_frame=calls/count, repeated_frames=sum(c > 1 for _, c, _ in values),
                self_per_frame_ms=cost/count, p50_ms=mid,
                p95_ms=sorted(times)[(95*count-1)//100], self_us_per_start=1000*cost/calls,
                example_seq=seq[example[0]], example_calls=example[1], example_ms=example[2])


def increases(s, low, controls):
    """Compare with nearby ordinary frames. Only inspect symbols seen at the spike."""
    hits = [(i, k) for k, i in enumerate(s.frames) if i in controls
            and low[i]["body_delta_ms"] >= 1 and (s.own[k] >= .2 or s.incl[k] >= 2)]
    if not hits:
        return
    lookup = {i: k for k, i in enumerate(s.frames)}
    for i, k in hits:
        frame = low[i]
        indices = [lookup.get(j) for j in controls[i]]
        calls = median(s.calls[j] if j is not None else 0 for j in indices)
        for metric, values in (("self", s.own), ("incl", s.incl)):
            if metric == "self":
                if frame["reason"] or values[k] < .2:
                    continue
                floor = .2
            else:
                # Nested time is only a pointer to a possible Lua entry point.
                floor = max(2., .2 * frame["body_delta_ms"])
                if values[k] < floor:
                    continue
            nearby = sorted(values[j] if j is not None else 0. for j in indices)
            base = median(nearby)
            delta = values[k] - base
            if delta < max(floor, .5 * base) or values[k] <= nearby[(90*len(nearby)-1)//100]:
                continue
            ratio = delta / frame["period_delta_ms"]
            yield i, dict(metric=metric, seq=frame["seq"], episode=frame["episode"],
                          delta_ratio=ratio,
                          period_ms=frame["period_ms"], calls=s.calls[k], base_calls=calls,
                          ms=values[k], base_ms=base, delta_ms=delta)


def summarize(name, hits):
    peak = max(hits, key=lambda h: h["delta_ms"])
    return dict(name=name, hits=len(hits), episodes=len({h["episode"] for h in hits}),
                sum_delta_ms=sum(h["delta_ms"] for h in hits), peak=peak,
                material=sum(h["delta_ratio"] >= .1 for h in hits))


def native_evidence(i, row, peers, cols, context):
    """A strong measured phase can narrow a severe stall, not identify a root cause."""
    if not peers or row["body_delta_ms"] < 1:
        return ""
    limit = max(20., .25 * row["period_delta_ms"])
    notes = []
    for key, title in (("scene_ms", "Scene"), ("submit_ms", "Renderer"),
                       ("read_ms", "getData"), ("c_ms", "C 独占（含 VM）")):
        values = cols[key]
        if key in ("scene_ms", "submit_ms") and not all(values[j] > 0 for j in peers):
            continue
        if key == "c_ms" and (row["script_delta_ms"] is None or key not in context
                              or context[key][1] < 20):
            continue
        delta = values[i] - median(values[j] for j in peers)
        if delta < limit:
            continue
        note = f"{title} {values[i]:.1f} ms（+{delta:.1f}）"
        if key in context:
            label, ms = context[key]
            if 20 <= ms <= values[i] + .05:
                note += f"，其中 {label} {ms:.1f} ms"
        notes.append(note)
    return " / ".join(notes)


def save_rows(path, fields, rows):
    with path.open("w", encoding="utf-8-sig", newline="") as f:
        out = csv.DictWriter(f, fieldnames=fields.split())
        out.writeheader()
        out.writerows(rows)


def link_peaks(source, rows, path):
    """Revisit only the small CSV of hits, never re-read the recording."""
    peaks = {r["peak"]["seq"] for r in rows}
    if not peaks or not source.available:
        return
    candidates = defaultdict(list)
    with path.open(encoding="utf-8-sig", newline="") as f:
        for item in csv.DictReader(f):
            seq = int(item["seq"])
            if seq in peaks and item["metric"] == "incl":
                candidates[seq].append((item["name"], float(item["delta_ms"])))
    for r in rows:
        nearby = sorted(candidates[r["peak"]["seq"]], key=lambda v: -v[1])
        r["sites"] = source.callsites(r["name"], nearby[:40])


class Opportunities:
    def __init__(self):
        self.series = {}
        self.modes = array("b")
        self.severe = {}

    def method(self, name, kind, flags):
        if kind not in (1, 3) or flags & 1 or name.startswith("<unattributed"):
            return None
        self.series[name] = Samples()
        return self.series[name]

    def frame(self, i, frame, error):
        flags = frame["flags"]
        valid = frame["lua_methods"] and not flags & BAD_METHODS and error <= .05 and frame["period_ms"]
        mode = (flags & 16) | int(bool(frame["trace_events"]))
        self.modes.append(mode if valid else -1)
        if frame["period_ms"] > SEVERE_MS:
            context = self.severe[i] = {}
            c = max((m for m in frame["lua_methods"] if m[1] == 2 and not m[2] & 1
                     and not m[0].startswith(("[C]:<", "<unattributed"))),
                    key=lambda m: m[3], default=None)
            if c:
                context["c_ms"] = (c[0], c[3])
            if frame["file_io"] and not flags & 256:
                file = max(frame["file_io"], key=lambda m: m["total_ms"])
                if file["path"] and "<truncated>" not in file["path"]:
                    context["read_ms"] = (file["path"], file["total_ms"])

    def finish(self, dest, seq, times, cols, coverage, low_ms, source_root):
        low, controls = classify(seq, times, cols, self.modes, low_ms)
        paired = {i: peers for i, peers in controls.items() if self.modes[i] >= 0}
        normal = [mode >= 0 and i not in low for i, mode in enumerate(self.modes)]
        count = sum(normal)
        steady, spikes, entries = [], [], []
        best = {"self": {}, "incl": {}}

        def details():
            for name, samples in self.series.items():
                row = steady_row(name, samples, normal, count, self.modes, coverage, seq)
                if row:
                    steady.append(row)
                groups = {"self": [], "incl": []}
                for i, hit in increases(samples, low, paired):
                    metric = hit["metric"]
                    yield dict(name=name, **hit)
                    # Keep anonymous and ubiquitous wrappers out of the entry shortlist.
                    if metric == "incl" and (len(samples.frames) >= .5 * len(seq)
                                             or ":<anonymous>" in name or ":?" in name):
                        continue
                    groups[metric].append(hit)
                    if hit["delta_ms"] > best[metric].get(i, 0):
                        best[metric][i] = hit["delta_ms"]
                        key = "lua" if metric == "self" else "entry"
                        low[i][key] = f'{name} +{hit["delta_ms"]:.3f} ms'
                for key, out in (("self", spikes), ("incl", entries)):
                    if groups[key]:
                        out.append(summarize(name, groups[key]))

        save_rows(dest/"low_lua.csv", "name metric seq episode period_ms calls base_calls ms base_ms delta_ms delta_ratio", details())
        steady.sort(key=lambda r: (-r["self_per_frame_ms"], r["name"]))
        save_rows(dest/"steady_lua.csv", "name started_frames coverage_pct calls_per_frame repeated_frames "
                  "self_per_frame_ms p50_ms p95_ms self_us_per_start example_seq example_calls example_ms", steady)
        for group in (spikes, entries):
            group.sort(key=lambda r: (-r["sum_delta_ms"], r["name"]))
        for i, row in low.items():
            if not row["lua"] and not row["reason"]:
                row["reason"] = "没有显著单项增量"
            if row["severe"]:
                row["native"] = native_evidence(i, row, controls.get(i), cols, self.severe[i])
        save_rows(dest/"low_frames.csv", "seq time_s period_ms threshold_ms severe body_ms script_ms episode "
                  "controls period_delta_ms body_delta_ms script_delta_ms reason lua entry native", low.values())
        source = SourceMap(source_root)
        # Keep both recurrent and one-off extremes visible.
        material = [r for r in spikes if r["material"]]
        worst = sorted(spikes, key=lambda r: -r["peak"]["delta_ms"])[:5]
        shortlist = {r["name"]: r for r in material[:10] + worst}
        for row in steady[:10] + list(shortlist.values()) + entries[:5]:
            row["source"] = source.locate(row["name"])
        link_peaks(source, shortlist.values(), dest/"low_lua.csv")
        return dict(coverage=coverage, low_ms=low_ms, severe_ms=SEVERE_MS,
                    source_root=str(source.root), source_available=source.available,
                    excluded=self.modes.count(-1), normal=count, steady=steady[:10],
                    steady_count=len(steady), low_count=len(low), matched=len(paired),
                    episodes=len({r["episode"] for r in low.values()}),
                    with_candidates=len(best["self"]), unresolved=dict(Counter(
                        r["reason"] for r in low.values() if r["reason"])),
                    spikes=list(shortlist.values()), entries=entries[:5],
                    severe=[low[i] for i in self.severe])
