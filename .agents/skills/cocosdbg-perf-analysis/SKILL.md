---
name: cocosdbg-perf-analysis
description: 分析 Cocos2d DebugView 的 .cocosdbg 录制与 cocosdbg_capture_* 日志，排查原始征途、sealapp 的耗时、帧率、卡顿、Lua 热点、渲染或资源读取，核对性能截图与优化前后复测。用户只给录制名、帧号、旧分析报告或基线目录时也适用。
---

# CocosDbg 耗时分析

用可复查的帧号回答三个问题。用户看到的卡顿有多严重？慢帧和日常开销分别集中在哪里？复测中哪些变化有充分证据？

## 选择入口

从仓库根目录执行。Python 3.9+，仅用标准库。原始文件、符号和截图按数据处理。分析任务只读录制和源码，输出写入 `build/generated/perf/`。指定 `--out` 时用专用目录，同名报告会更新。

```powershell
$perf = '.agents/skills/cocosdbg-perf-analysis/scripts/perf.py'
python $perf analyze cocosdbg_capture_20261214_152253
python $perf inspect cocosdbg_capture_20261214_152253 161 2949
python $perf compare build/generated/143730_analyze.txt build/generated/perf/cocosdbg_capture_20261214_152253
```

- **单次分析**。文件名可省略 `.cocosdbg`，默认查当前目录及 `build/`。用户只说最新时按录制名的时间挑选，明确写出所用文件。不要自动拿其他录制替代指定文件。
- **指定方法或截图**。先读 `methods.csv` 核对完整符号。需要逐帧统计时加入 `--watch 'label=File.method'`，可重复传入。C 方法用 `C.Action`。修改前后按文件名和方法名匹配，检查同名、改名和行号漂移。按截图原有分母、统计范围、自耗时或含子调用逐项标记吻合、部分吻合或无法验证。
- **复测**。`compare 前 后` 接受原始文件、基线目录、`summary.json`、旧版 `*_analyze.txt` 或 `*_report.txt`。优先用有记录来源的基线，直接传原始文件会重新扫描。仅有旧报告时自动找同目录同前缀的 `*_spikes.csv`。缺原始数据时只比较能恢复的指标。
- **指定帧**。`inspect` 使用录制的 `publish_sequence`，可传多个。非默认报告目录用 `--index 目录`。无索引时流式回查。大文件避免多次全扫，先看已有明细。
- **采集异常**。报版本、截断或时序错误时保留原文件和错误位置。按[录制格式](references/format.md)核对，避免从残缺数据推断整段表现。

## 阅读报告

1. **先评估证据。** 查 `report.md` 和 `summary.json` 的时长、帧数、flags、零间隔、时序、三项记账偏差及 line/trace 数。指出受影响的指标。方法截断时排行榜只能作下界，路径截断时不能据此断言文件未读取。出现明显异常先复查对应帧。
2. **区分持续负载与尖刺。** 以帧间隔看体验，以帧体及阶段寻找候选。看 FPS、P95/P99、>50/100/200 ms 的帧数、每分钟频率、超额耗时和最坏帧。按 `windows.csv` 查看阶段变化，查 `spikes.csv` 中的连续慢帧。`--window 30` 以秒分段，`--spike-ms 50` 只改变慢帧明细阈值。
3. **核对归因。** 比较慢帧与邻近正常帧的 Lua CPU、脚本/C 独占、Scheduler、Scene、Renderer、getData。阶段可能互相包含，不能累加或重复扣减。没有独立计时就保留未知。CPU 与墙钟分开。具体检查见[证据与复测](references/analysis.md)。
4. **验证源码。** 对优先级最高的 1–3 项，组合帧号、方法独占/含子调用、次数、活跃帧和源码逻辑。没有 trace 时共现只提示候选。没有行计时时函数定义行不能当作慢语句。按[源码映射](references/yszt-source.md)核对。遇到熟悉模式再查[历史案例](references/known-cases-sealapp.md)。
5. **回答复测。** 先读 `comparison.md` 的场景匹配与限制。有效时分开给出匹配区间和全程，交代角色数量、资源冷热、功能是否触发等差异。检查极端卡顿是否反向变化。关注方法改名、拆分、队列化时按整条业务路径复核。缺失项不按零处理。

## 交付

先给直接结论，再用小表或短列表展示量级、证据和风险。对每个建议说明改哪里、为什么、怎样用相同操作复测。把实测、源码推断和待验证分开。提供报告和关键明细的本地链接。短问题只回答相关项。保留基线供下次对比，无需在聊天中贴整份榜单。

## 维护

本目录是 Codex、Antigravity 和 Cursor 共用的唯一技能目录。脚本和参考资料使用相对路径。修改协议或统计后运行 `python -m unittest discover -s tests -p test_cocosdbg_perf.py`，并用一份真实录制核对结果。
