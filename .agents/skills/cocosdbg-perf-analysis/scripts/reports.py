"""Render reports from persisted metrics only."""
from capture_metrics import symbol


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


def location(row):
    src = row["source"]
    if not src.get("path"):
        return src["status"]
    if not src.get("line"):
        return f'{src["path"]}:{src["recorded"]}（{src["status"]}）'
    drift = "" if src["line"] == src["recorded"] else f'（录制 {src["recorded"]}，需核对）'
    if src.get("inferred"):
        drift += "（按文件名推断）"
    return f'{src["path"]}:{src["line"]}{drift}'


def review_prompt(row):
    hints = row["source"].get("hints")
    if hints:
        return "。".join(hints)
    if "peak" in row:
        peak = row["peak"]
        if not peak["calls"]:
            return "跨帧执行，回查前帧入口"
        if not peak["base_calls"]:
            return "对照调用中位数为零，核对触发条件与批量工作"
        if peak["calls"] > peak["base_calls"] * 1.5:
            return "调用量抬升，核对对象数、批处理和重复触发"
        return "核对单次工作量、输入规模及分支"
    return "按对象数归一化，检查重复查询" if row["calls_per_frame"] > 1 else "核对无状态变化时能否跳过"


def review_queue(o):
    """Shortlist concrete source checks. Business-level deduplication needs source review."""
    steady = o["steady"] if o["normal"] >= 30 else []
    steady = sorted(steady, key=lambda r: not r["source"].get("specific"))
    spikes = sorted(o["spikes"], key=lambda r: (not r.get("sites"), not r["material"]))
    selected, names, peaks = [], set(), set()

    def pick(rows, limit):
        for r in rows:
            if len(selected) >= limit:
                break
            src = r["source"]
            if src.get("line") != src.get("recorded") or not src.get("hints"):
                continue
            key = (src["path"], src["line"])
            peak = r.get("peak", {}).get("seq")
            if key in names or peak in peaks:
                continue
            selected.append(r)
            names.add(key)
            if peak is not None:
                peaks.add(peak)

    pick(steady, 2)
    pick(spikes, 5)
    pick(steady, 5)
    return selected


def priorities(a, o):
    rows = review_queue(o)
    if not rows:
        return
    a += ["", f"## 优先复查的 {len(rows)} 项 Lua 操作", "",
          "先按实测开销筛选，再核对当前源码定义与操作。以下是文本匹配线索，需要确认实际走到的分支和输入。"]
    for n, r in enumerate(rows, 1):
        if "peak" in r:
            p = r["peak"]
            evidence = (f'low 帧 {p["seq"]}，相对邻近对照中位数，调用从 {p["base_calls"]:g} 次变为 '
                        f'{p["calls"]} 次，独占从 {p["base_ms"]:.3f} 增至 {p["ms"]:.3f} ms。'
                        f'共在 {r["episodes"]} 段命中。')
            if r.get("sites"):
                site = r["sites"][0]
                evidence += f'同帧可查 {symbol(site["name"])} 的同名调用点 `{site["path"]}:{site["line"]}`。'
        else:
            evidence = (f'常驻，覆盖 {r["coverage_pct"]:.2f}% 的帧，普通帧平均 '
                        f'{r["calls_per_frame"]:.2f} 次、独占 {r["self_per_frame_ms"]:.3f} ms。'
                        f'第 {r["example_seq"]} 帧调用 {r["example_calls"]} 次。')
        a += ["", f'{n}. **{symbol(r["name"])}**（`{location(r)}`）{evidence}',
              f'   {review_prompt(r)}。']


def optimization(a, d):
    o = d["optimization"]
    priorities(a, o)
    rule = (f'固定 {o["low_ms"]:g} ms' if o["low_ms"] else
            "同一连续段前后各 60 帧内其他帧间隔中位数的 1.5 倍，最高 200 ms")
    a += ["", "## 1. 几乎每帧调用的 Lua 操作", "",
          f'全程至少 {o["coverage"]:.1%} 的帧有新调用。共 {o["steady_count"]} 项，按 {o["normal"]} 个可用普通帧的平均独占排序，展示前 10 项。'
          f'共 {o["excluded"]} 帧因零间隔、缺方法或采集异常不参与 Lua 估算。']
    if d["n"] < 30 or o["normal"] < 30:
        a += ["", "**普通帧样本少于 30 帧，暂不足以判断长期负载。**"]
    if o["steady"]:
        table(a, "Lua 方法 | 调用覆盖率 | 次/普通帧 | 独占 ms/普通帧 | P50 / P95 ms | 示例帧 | 当前源码 | 待核对操作",
              ([symbol(r["name"]), f'{r["coverage_pct"]:.2f}%', r["calls_per_frame"],
                r["self_per_frame_ms"], f'{r["p50_ms"]:.3f} / {r["p95_ms"]:.3f}',
                r["example_seq"], location(r), review_prompt(r)] for r in o["steady"]))
    else:
        a += ["", "没有满足覆盖率且普通帧有独占开销的 Lua 方法。", ""]
    a += ["## 2. low 帧额外执行的 Lua 操作", "",
          f'帧间隔严格超过{rule}。共 **{o["low_count"]} 帧，{o["episodes"]} 段**，'
          f'{o["matched"]} 帧有可用 Lua 对照，{o["with_candidates"]} 帧有 Lua 独占候选。',
          "", "每侧最多取 8 个普通帧，合计至少 3 帧。优先列出独占增量曾达到帧间隔增量 10% 的方法，按命中帧累计增量排序，再补独占峰值增量最大的 5 项。"
          "次数与独占比较峰值帧和对照中位数。增量比仅供判断量级，不能解释为因果占比或优化收益。"]
    if o["spikes"]:
        table(a, "Lua 方法 | 命中帧 / 段 | 增量比 ≥10% 帧 | 累计增量 ms | 峰值帧 | 间隔 ms | 次数（对照 → 峰值） | 独占 ms（对照 → 峰值） | 当前源码 | 待核对操作",
              ([symbol(r["name"]), f'{r["hits"]} / {r["episodes"]}', r["material"], r["sum_delta_ms"], p["seq"],
                p["period_ms"], f'{p["base_calls"]:g} → {p["calls"]}',
                f'{p["base_ms"]:.3f} → {p["ms"]:.3f}', location(r), review_prompt(r)]
               for r in o["spikes"] for p in [r["peak"]]))
    else:
        a += ["", "没有足够证据将 low 帧关联到具体 Lua 独占增量。", ""]
    if o["unresolved"]:
        a += ["未定位到独占候选的帧中，" + "，".join(f"{k} {v} 帧" for k, v in o["unresolved"].items()) + "。", ""]
    sites = [(r, site) for r in o["spikes"] for site in r.get("sites", [])]
    if sites:
        a += ["### 从峰值回查业务调用点", "",
              "同帧含子调用耗时升高，当前源码中也有同名调用。需核对实际对象、版本和分支，同名匹配无法确认调用关系。"]
        table(a, "峰值帧 | 独占候选 | 可能的调用方 | 调用点 | 调用方含子调用增量 ms",
              ([r["peak"]["seq"], symbol(r["name"]), symbol(site["name"]),
                f'{site["path"]}:{site["line"]}', site["incl_delta_ms"]] for r, site in sites))
    if o["entries"]:
        a += ["### Lua 入口线索", "", "只展示出现在不足半数帧的具名方法。含子调用时间可能包含同一批下游工作。仅用于回查调用点，不累加或认定为根因。"]
        table(a, "入口 | 命中帧 | 峰值帧 | 含子调用增量 ms | 源码",
              ([symbol(r["name"]), r["hits"], r["peak"]["seq"], r["peak"]["delta_ms"], location(r)]
               for r in o["entries"]))
    a += ["### 严重卡顿（帧间隔 > 200 ms）", "",
          f'共 {len(o["severe"])} 帧。原生阶段仅在有明显计时增量时列出，可能嵌套。完整明细见 low_frames.csv。']
    if o["severe"]:
        table(a, "帧号 | 间隔 ms | 帧体增量 ms | 脚本独占增量 ms | 最大 Lua 独占增量或缺口 | 原生阶段线索",
              ([r["seq"], r["period_ms"], r["body_delta_ms"], r["script_delta_ms"],
                r["lua"] or r["reason"], r["native"] or "证据不足"]
               for r in sorted(o["severe"], key=lambda r: -r["period_ms"])[:25]))
    a += ["", f'源码根目录 `{o["source_root"]}`' + ("。" if o["source_available"] else " 不可用。"),
          "源码提示来自当前文件的局部文本匹配，行号用于复查。需确认代码版本、实际分支、输入是否重复及缓存失效条件。",
          "完整符号和普通帧统计见 steady_lua.csv。逐项增量见 low_lua.csv，按帧号关联 low_frames.csv 的对照帧。", ""]


def single(d):
    p = d["stats"]["period_ms"]
    a = [f"# Lua 优化排查 · {d['capture']}", "",
         f"{d['n']:,} 帧，{d['seconds']:.2f} 秒，平均 **{d['fps']:.2f} FPS**。"
         f"帧间隔 P95 为 {p['p95']:.2f} ms，P99 为 {p['p99']:.2f} ms，最长 {p['max']:.2f} ms。",
         "", quality(d)]
    if "optimization" in d:
        optimization(a, d)
    a += ["## 附录 · 录制概况", "",
          "单位为 ms。分位数取最近秩。CPU = 脚本独占 + C 独占。各阶段可嵌套，禁止相加或重复扣减。"]
    titles = dict(period_ms="帧间隔", drawscene_ms="帧体", cpu_ms="Lua CPU", script_ms="脚本独占",
                  c_ms="C 独占", wall_ms="Lua 墙钟", outside_ms="帧外")
    table(a, "指标 | 均值 | P50 | P95 | P99 | 最大 | 与帧间隔相关系数", (
        [v, *(d["stats"][k][f] for f in ("mean", "p50", "p95", "p99", "max")),
         d["correlations"].get(k)] for k, v in titles.items()
        if k != "outside_ms" or d["version"] >= 6))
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
    a += [f"每 {d['window']:g} 秒的分段见 windows.csv。固定阈值 >{d['spike_ms']:g} ms 共 "
          f"{d['spike_count']} 帧，见 spikes.csv。"]
    if d.get("custom_watch"):
        a += ["", "## 指定关注方法", "", "以下耗时含子调用。重复帧指同帧新调用至少两次。"]
        table(a, "方法 | 调用 | 活跃帧 | 重复帧 | 全程 ms/帧 | 峰值帧",
              ([v["selector"], v["calls"], v["active"], v["repeated"], v["per_frame"], v["peak_seq"]]
               for k in d["custom_watch"] for v in [d["watch"][k]]))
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
    if "optimization" in left and "optimization" in right:
        x, y = left["optimization"], right["optimization"]
        if x["low_ms"] != y["low_ms"] or x["coverage"] != y["coverage"]:
            a += ["两次筛选参数不同，跳过 Lua 候选对比。"]
        else:
            a += ["仅比较两边入选且路径和方法名能配对的 Lua 候选。"]
        if x["low_ms"] is None or y["low_ms"] is None:
            a += ["自动阈值随场景节奏变化，请同时核对固定阈值和 >200 ms 卡顿。"]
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
