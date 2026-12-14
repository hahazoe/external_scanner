"""Render reports from persisted metrics only."""
from capture_metrics import STAGES


def fmt(x):
    if x is None:
        return "—"
    if isinstance(x, float):
        if 0 < abs(x) < .0001:
            return f"{x:.3g}"
        return f"{x:.4f}".rstrip("0").rstrip(".")
    return str(x)


def table(lines, head, rows):
    lines.extend(["", "| " + head + " |", "|" + "---|" * (head.count("|")+1)])
    for row in rows:
        lines.append("| " + " | ".join(fmt(v).replace("|", r"\|").replace("\n", " ") for v in row) + " |")
    lines.append("")


def quality(d):
    if d.get("legacy"):
        return ("旧文本仅保留取整后的分布和部分榜单。分位算法可能相差一帧，慢帧来自配套 CSV，"
                "缺少全量帧号和采集标志，区间按帧号连续估算。") + " ".join(d["warnings"])
    flags = "、".join(f"{k} × {v}" for k, v in d["flags"].items()) or "无"
    errors = max(d["errors"].values())
    note = (f"v{d['version']}，时序异常 {d['discontinuities']}，零间隔 {d['zero_period']}，标志 {flags}。"
            f"CPU 与脚本、C 独占及方法求和的最大偏差 {errors:.6f} ms。"
            f"行记录 {d['lines']}，事件 {d['events']}。")
    if errors > .05 or d["discontinuities"] or d["zero_period"]:
        note += " **先核对采集完整性，归因可信度受限。**"
    if d["ambiguous"]:
        note += " 多个符号合并，请核对 methods.csv 中的 " + "、".join(d["ambiguous"]) + "。"
    return note


def single(d):
    p = d["stats"]["period_ms"]
    a = [f"# 帧耗时分析 · {d['capture']}", "",
         f"{d['n']:,} 帧，{d['seconds']:.2f} 秒，平均 **{d['fps']:.2f} FPS**。"
         f"帧间隔 P95 为 {p['p95']:.2f} ms，P99 为 {p['p99']:.2f} ms，最长 {p['max']:.2f} ms。",
         "", quality(d), "", "## 帧间隔与阶段耗时", "",
         "单位为 ms。分位数取最近秩。CPU = 脚本独占 + C 独占。各阶段可嵌套，禁止相加或重复扣减。"]
    titles = dict(period_ms="帧间隔", drawscene_ms="帧体", cpu_ms="Lua CPU", script_ms="脚本独占",
                  c_ms="C 独占", wall_ms="Lua 墙钟", outside_ms="帧外", update_ms="Scheduler",
                  scene_ms="Scene", submit_ms="Renderer", read_ms="getData")
    table(a, "指标 | 均值 | P50 | P95 | P99 | 最大 | 与帧间隔相关系数", (
        [v, *(d["stats"][k][f] for f in ("mean", "p50", "p95", "p99", "max")),
         d["correlations"].get(k)] for k, v in titles.items()
        if (k not in STAGES or k in d["stages"]) and (k != "outside_ms" or d["version"] >= 6)))
    a.append(f"Lua CPU 累计耗时 / 帧间隔总和为 {d['stats']['cpu_ms']['mean']/p['mean']:.1%}。"
             "相关系数只说明同步变化，未记录的阶段不参与排名。")
    table(a, "严格超过 ms | 帧数 | 占比 % | 帧/分 | 超额 ms/分", (
        [k, v["count"], v["pct"], v["per_min"], v["excess_ms_per_min"]] for k, v in d["tail"].items()))
    memory = [("mem_kb", "Lua 堆"), ("proc_ws_kb", "工作集"), ("proc_private_kb", "私有提交")]
    measured = [(k, label) for k, label in memory if d["stats"][k]["max"] > 0]
    if measured:
        a.append("## 内存观测")
        table(a, "指标 | 平均 MiB | P95 MiB | 最大 MiB",
              ([label, *(d["stats"][k][f]/1024 for f in ("mean", "p95", "max"))] for k, label in measured))
    a.append("## 慢帧时间线")
    a.extend(["", f"超过 {d['spike_ms']:g} ms 共 {d['spike_count']} 帧。按发生顺序列出最慢的至多 25 帧。"
              "原生阶段列的 0 可能表示未采集。"])
    table(a, "帧号 | 秒 | 间隔 | Lua CPU | 更新 | Scene | Renderer | getData | 首位独占 ms × 次数",
          ([s[k] for k in "seq t dt cpu update scene submit io top".split()] for s in d["peaks"]))
    a.append(f"## 每 {d['window']:g} 秒的变化")
    table(a, "起始秒 | 首帧 | 末帧 | 帧数 | P95 ms | >50 ms 帧 | Lua CPU 均值 ms",
          ([s[k] for k in "start first last frames p95 slow cpu_ms".split()] for s in d["segments"][:40]))
    a += ["完整分段见 windows.csv。", "", "## 方法独占热点"]
    table(a, "录制符号 | 调用数 | 总独占 ms | 独占 ms/帧 | 峰值帧 | 该帧独占 ms",
          ([name, r[1], r[3], r[3]/d["n"], r[9], r[7]] for name, r in d["top"]))
    a += ["## 关注方法", "", "以下耗时含子调用，分位数只统计活跃帧。重复帧指同帧调用至少两次。"]
    table(a, "方法 | 调用 | 活跃帧 | 同帧 >50 ms | 重复帧 | 全程 ms/帧 | 活跃 P50 | 活跃 P95 | 峰值 ms | 峰值帧",
          ([v["selector"], v["calls"], v["active"], v["slow50"], v["repeated"], v["per_frame"],
            v["active_ms"]["p50"], v["active_ms"]["p95"], v["active_ms"]["max"], v["peak_seq"]]
           for v in d["watch"].values() if v["active"]))
    missing = [v["selector"] for v in d["watch"].values() if not v["active"]]
    if missing:
        a.append("未观测到 " + "、".join(missing) + "。请核查功能是否触发或符号是否更名。")
    a += ["", "帧号使用 publish_sequence。明细见 frames.csv、spikes.csv、methods.csv、cpp.csv、io.csv 和 lines.csv。"
          "方法行号通常是定义位置。同帧出现无法证明调用关系。保留 summary.json 供复测使用。"]
    return "\n".join(a) + "\n"


def comparison(left, right, report):
    a = ["# 性能复测", ""]
    for label, d in zip(("优化前", "优化后"), (left, right)):
        a += [f"**{label}** {d['capture']}，{d['n']:,} 帧，{d['seconds']:.2f} 秒。{quality(d)}", ""]
    a.extend(["## 全程变化摘要", "",
              f"FPS {left['fps']:.2f} → {right['fps']:.2f}，"
              f"P95 {left['stats']['period_ms']['p95']:.2f} → {right['stats']['period_ms']['p95']:.2f} ms，"
              f"最慢帧 {left['stats']['period_ms']['max']:.2f} → {right['stats']['period_ms']['max']:.2f} ms。"])
    for threshold in ("50", "200", "500"):
        if all(threshold in r["tail"] for r in (left, right)):
            x, y = [r["tail"][threshold]["per_min"] for r in (left, right)]
            trend = "增加" if y > x else "减少" if y < x else "持平"
            a.append(f"- 超过 {threshold} ms 的帧每分钟 {x:.2f} → {y:.2f}（{trend}）。")
    a.extend(["", "## 路线核对"])
    if report["reason"]:
        a.extend(["", "跳过区间比较。" + report["reason"] + "。全程差异可能受场景影响。", ""])
    else:
        a.extend(["", "按地图读取路径集合及先后顺序匹配。区间左闭右开，第一组为总区间，其余为分段。"
                  "同一路线仍可能存在角色密度、缓存和操作差异。"])
        table(a, "样本 | 帧范围 | 秒 | FPS | >50 ms 帧 | >50 ms 帧/分 | >100 ms 帧 | >200 ms 帧",
              ([label, f"[{v['start']}, {v['stop']})", v["seconds"], v["fps"], v["counts"]["50"],
                v["per_min"]["50"], v["counts"]["100"], v["counts"]["200"]]
               for group in report["intervals"] for label, v in (("前", group["before"]), ("后", group["after"]))))
    if report["intervals"]:
        a.extend(["地图路径组大小按顺序为 " + " → ".join(map(str,
                  [report["intervals"][0]["start_paths"]] +
                  [v["stop_paths"] for v in (report["intervals"][1:] or report["intervals"])])) +
                  "。匹配时核对的是各组完整路径。", ""])
    a.extend(["## 全程对比", "", "变化按（后 − 前）/ 前计算。时长不同时优先看每分钟帧数和超额耗时。"
              "破折号表示缺数据或分母为零。"])
    table(a, "指标 | 前 | 后 | 变化", (
        [r["label"], r["before"], r["after"], None if r["change_pct"] is None else f"{r['change_pct']:+.2f}%"]
        for r in report["metrics"]))
    a.extend(["## 同名方法", "", "含子调用的全程均值可能受触发频率影响。未命中榜单或改名的方法保留空值。"])
    table(a, "方法 | 前调用 | 后调用 | 前含子调用 ms/帧 | 后含子调用 ms/帧 | 前活跃 P95 | 后活跃 P95", (
        [m["selector"], *[v.get(k) for k in ("calls", "per_frame") for v in (x, y)],
         *[v.get("active_ms", {}).get("p95") for v in (x, y)]]
        for m in report["observations"] for x, y in [(m["before"] or {}, m["after"] or {})]))
    a.extend(["## 独占开销与触发频率", "", "按总帧数和调用次数分别归一化。旧峰值榜只保留独占总量和次数时，含子调用列留空。"])
    def normalized(w, n):
        if not w or "self_ms" not in w:
            return [None, None, None]
        return [w["calls"]/n, w["self_ms"]/n, w["self_ms"]*1000/w["calls"] if w["calls"] else None]
    table(a, "方法 | 前次/帧 | 后次/帧 | 前独占 ms/帧 | 后独占 ms/帧 | 前独占 μs/次 | 后独占 μs/次",
          ([m["selector"], *[item for pair in zip(normalized(m["before"], left["n"]),
                                                   normalized(m["after"], right["n"])) for item in pair]]
           for m in report["observations"]))
    return "\n".join(a)
