"""Select slow frames and report co-occurrence, without inferring parentage."""
import io
import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cocosdbg_reader import iter_frames, header, read_at

FLAG_INTERVAL_LIMITED = 0x80


def pearson(a, b):
    n = len(a)
    if n < 3:
        return float("nan")
    ma = sum(a) / n
    mb = sum(b) / n
    va = sum((x - ma) ** 2 for x in a)
    vb = sum((x - mb) ** 2 for x in b)
    if va <= 0 or vb <= 0:
        return float("nan")
    return sum((a[i] - ma) * (b[i] - mb) for i in range(n)) / (va * vb) ** 0.5


def main():
    if len(sys.argv) < 2:
        sys.stderr.write("usage: caller_attribution.py <capture.cocosdbg> "
                         "[report.txt] [body=25 | self=substr,ms]\n")
        return 64
    path = sys.argv[1]
    out_path = sys.argv[2] if len(sys.argv) > 2 else \
        os.path.splitext(path)[0] + "_callers.txt"
    sel = sys.argv[3] if len(sys.argv) > 3 else "body=25"

    version, n = header(path)
    if not n:
        return 1
    if sel.startswith("body="):
        threshold = float(sel[5:])
        def selected(f):
            return f["drawscene_ms"] >= threshold
    elif sel.startswith("self="):
        sub, ms = sel[5:].rsplit(",", 1)
        threshold = float(ms)
        def selected(f):
            return any(sub in m["name"] and m["self_ms"] >= threshold for m in f["lua_methods"])
    else:
        return 64

    freq = defaultdict(int)
    agg = defaultdict(lambda: [0., 0., 0])
    spikes = []
    for index, f in enumerate(iter_frames(path)):
        if not index:
            t0 = f["begin_s"]
        hit = selected(f)
        for m in f["lua_methods"]:
            if m["started"] or m["incl_ms"] or m["self_ms"]:
                freq[m["name"]] += 1
                if hit:
                    r = agg[m["name"]]
                    r[0] += m["incl_ms"]
                    r[1] += m["self_ms"]
                    r[2] += 1
        if hit:
            spikes.append({k: f[k] for k in ("offset", "cpu_ms", "drawscene_ms",
                                             "script_ms", "c_ms", "flags", "wall_ms", "hook_events")})

    def details():
        with open(path, "rb") as src:
            for entry in spikes:
                yield read_at(src, version, entry["offset"])

    desc = sel
    out = io.open(out_path, "w", encoding="utf-8")
    def w(s=""):
        out.write(s + "\n")

    w("capture: %s" % path)
    w("frames: %d ; spike frames: %d (%s)" % (n, len(spikes), desc))
    if not spikes:
        w("(no spike frames matched)")
        out.close()
        print("report written: %s" % out_path)
        return 0

    w("")
    w("== A. aggregate over spike frames, ranked by inclusive time ==")
    w("  (base = in how many of the %d frames the method runs at all)" % n)
    w("  %-9s %-9s %-6s %-7s %-7s  %s" %
      ("sum_incl", "sum_self", "hit", "hit/n", "base", "name"))
    for name, (inc, slf, hits) in sorted(agg.items(), key=lambda kv: -kv[1][0])[:45]:
        w("  %-9.2f %-9.2f %-6d %-7.2f %-7d  %s" %
          (inc, slf, hits, hits / float(len(spikes)), freq[name], name))

    w("")
    w("== B. rare co-triggered methods (candidate spike-only work) ==")
    w("  filter: hits >= half the spike frames AND base <= 3x spike frames")
    cand = [(nm, v) for nm, v in agg.items()
            if v[2] >= max(2, (len(spikes) + 1) // 2) and freq[nm] <= 3 * len(spikes)]
    for name, (inc, slf, hits) in sorted(cand, key=lambda kv: -kv[1][0])[:45]:
        w("  hit=%-4d/%d  base=%-5d  sum_incl=%-8.2f  sum_self=%-8.2f  %s" %
          (hits, len(spikes), freq[name], inc, slf, name))
    if not cand:
        w("  (none matched the filter)")

    w("")
    w("== C. inclusive ranking, worst spike frame ==")
    worst = max(spikes, key=lambda f: f["drawscene_ms"])
    with open(path, "rb") as src:
        worst = read_at(src, version, worst["offset"])
    w("  worst frame: seq=%d t=%.2fs body=%.2f ms lua_cpu=%.2f ms "
      "script=%.2f c=%.2f flags=0x%08X" %
      (worst["publish_sequence"], worst["begin_s"] - t0, worst["drawscene_ms"],
       worst["cpu_ms"], worst["script_ms"], worst["c_ms"], worst["flags"]))
    w("  Co-occurrence alone cannot resolve callers.")
    rows = sorted([m for m in worst["lua_methods"] if m["incl_ms"] > 0.05],
                  key=lambda m: -m["incl_ms"])
    w("  %-9s %-9s %-8s %-6s  %s" % ("incl", "self", "self%", "calls", "name"))
    for m in rows[:30]:
        pct = 100.0 * m["self_ms"] / m["incl_ms"] if m["incl_ms"] > 0 else 0.0
        w("  %-9.3f %-9.3f %-8.1f %-6d  %s" %
          (m["incl_ms"], m["self_ms"], pct, m["started"], m["name"]))

    w("")
    w("== D. per-frame summary ==")
    w("  %-8s %-8s %-8s %-10s %-10s %s" %
      ("seq", "t(s)", "body", "lua_cpu", "flags", "top inclusive (excluding generic ancestors)"))
    for f in details():
        tops = sorted([m for m in f["lua_methods"]
                       if m["incl_ms"] > 0.5 and freq[m["name"]] <= 3 * len(spikes)],
                      key=lambda m: -m["incl_ms"])[:3]
        w("  %-8d %-8.2f %-8.2f %-10.2f 0x%08X %s" %
          (f["publish_sequence"], f["begin_s"] - t0, f["drawscene_ms"], f["cpu_ms"], f["flags"],
           "; ".join("%s %.2fms" % (m["name"][-46:], m["incl_ms"]) for m in tops)))

    w("")
    w("== E. lua_cpu identity and wall trust ==")
    id_errs = [abs(f["cpu_ms"] - f["script_ms"] - f["c_ms"]) for f in spikes]
    w("  spike frames: max |cpu - script - c| = %.4f ms" %
      (max(id_errs) if id_errs else 0.0))
    w("  occupancy metric is lua_cpu (= script + C). lua_wall is a busy-union.")
    lim = sum(1 for f in spikes if f["flags"] & FLAG_INTERVAL_LIMITED)
    w("  spike frames with INTERVAL_LIMITED(0x80): %d / %d" % (lim, len(spikes)))
    if lim > max(2, len(spikes) // 5):
        exc = [f["cpu_ms"] - f["wall_ms"] for f in spikes]
        w("  r(lua_cpu - lua_wall, hook_events) = %+.3f" %
          pearson(exc, [float(f["hook_events"]) for f in spikes]))
        w("  ! dense 0x80: this looks like an OLD capture where busy intervals")
        w("    were sliced per hook and truncated at 4096. Use lua_cpu / self_ms,")
        w("    NOT lua_wall.")
    else:
        w("  0x80 is sparse; do not treat wall truncation as the default story.")
        w("  Single-thread new captures should have wall ~ cpu.")
    out.close()
    print("report written: %s" % out_path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
