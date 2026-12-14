# Cocos2d DebugView 项目指南

本文件供 Codex、Antigravity 和 Cursor 共用。命令从仓库根目录运行。项目概览、依赖和构建说明见 [README.md](README.md)。

## 按任务选择资料

- 分析 `.cocosdbg`、`cocosdbg_capture_*`、Lua 卡顿、截图或前后复测时，先读 [cocosdbg-perf-analysis](.agents/skills/cocosdbg-perf-analysis/SKILL.md)。该目录包含完整的脚本与参考资料。只做离线分析时，保留原始录制和游戏文件，报告写入 `build/generated/perf/`。
- 修改录制协议时，同时核对 [序列化实现](debugview/recording_io.cpp)、[Python 读取器](.agents/skills/cocosdbg-perf-analysis/scripts/cocosdbg_reader.py) 和 [格式说明](.agents/skills/cocosdbg-perf-analysis/references/format.md)。录制版本与 [IPC 版本](common/profiler_ipc.h) 分开维护。

## 开发和验证

- 本项目面向 Windows 32 位 Cocos2d-x 和 Lua 5.1。原生构建及自测入口为 [build.bat](build.bat)，Lua 源码目录为 `../Lua_5_1_4/src`。改动原生代码后检查相关自测结果。
- 性能分析技能和 `tools/bench_config_load/` 使用的 YSZT “解密后的源码”默认位于 `E:/YSZT_lua_decrypted`，逻辑在 `src/`，UI 在 `res/`。沿用 `YZST_LUA_ROOT` 环境变量，分析时可用 `--source-root` 指定根目录。
- 帧内计时应满足 Lua CPU 约等于脚本独占与 C 独占之和，也应约等于各方法独占之和。帧外时间单独统计。嵌套阶段不能重复累加或扣减。
- Python 离线分析使用 Python 3.9 及以上版本和标准库。修改脚本后运行 `python -m unittest discover -s tests -p test_cocosdbg_perf.py`。
- 共享规则维护在本文件。技能按 `.agents/skills/<名称>/SKILL.md` 组织，保留 YAML 的 `name` 和 `description`。脚本和资料放在同级 `scripts/` 与 `references/`。避免创建多份同名技能。

## Windows 文件与链接

- 项目文档使用 UTF-8 和正斜杠相对链接。聊天中按客户端支持的格式链接真实文件。需要绝对路径时使用盘符和正斜杠，避免反斜杠被编码后打不开。
- 介绍目录时优先链接其中的 `README.md`、`SKILL.md` 或实际报告。若客户端无法打开本地链接，提供可复制的相对路径。需要在资源管理器中查看时可使用 `explorer.exe .`。
