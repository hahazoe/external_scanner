# 项目记录索引

[项目指南](../../AGENTS.md) 汇总当前约定。[性能分析技能](../skills/cocosdbg-perf-analysis/SKILL.md) 提供可运行的命令和统计口径。以下记录保留历史背景，按任务选读。

## 性能与录制

| 记录 | 可查内容 |
|---|---|
| [项目长期备忘](history/MEMORY.md) | 早期构建环境、计时守恒、错误展开与回归用例 |
| [2026-09-17](history/2026-09-17.md) | 项目结构、优化记录和热重载调试笔记 |
| [2026-09-18](history/2026-09-18.md) | 五次录制、计时审计、行级统计和格式升级 |
| [sealapp 历史案例](history/sealapp-antipatterns.md) | 邀请列表、配置遍历、渲染尖刺与当时的验证结果 |

当前录制格式以 [recording_io.cpp](../../debugview/recording_io.cpp) 为准。旧版观察到的 hook 开销、墙钟截断和渲染耗时比值不能直接套用到新样本。复测先看[分析口径](../skills/cocosdbg-perf-analysis/references/analysis.md)。

## 崩溃报告

| 记录 | 可查内容 |
|---|---|
| [2026-10-19](history/2026-10-19.md) | 历史批量解析流程与符号匹配 |
| [2026-10-20](history/2026-10-20.md) | 多版本符号包与分组 |
| [2026-10-21](history/2026-10-21.md) | 单日报告与统计范围 |
| [2026-10-22](history/2026-10-22.md) | 用户反馈、堆栈排版与符号精简 |

仓库中的单条堆栈工具见 [analyze_dump_stack.py](../../analyze_dump_stack.py)。旧笔记提及的用户级技能、外部脚本和本机环境需另行核实。归档中已隐去符号包密码。
