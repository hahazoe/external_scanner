# Cocos2d DebugView

针对 **Windows 32 位、Cocos2d-x + Lua 5.1** 进程的外部调试与性能分析工具。

DebugView 作为独立窗口运行：扫描目标进程中的 Lua VM 和 Cocos2d 导出，注入采集 DLL，再通过共享内存把逐帧数据拉回本机 UI。运行期间不在游戏场景里创建显示节点，也不把逐帧数据写到磁盘（主动保存录制除外）。

适用目标大致是：带可见主窗口、Cocos2d-x（`libcocos2d.dll` / 改名 DLL / 静态链进主 exe）+ **Lua 5.1 或 LuaJIT 2.x**（常伪装成 `lua51.dll`）的 32 位进程。`Director::drawScene` 可从 PE 导出或旁路 PDB 解析。不同游戏的 dump 与录制互不绑定。

## 能力概览

- 实时曲线：DrawScene Body、帧间隔 DeltaTime、Renderer submit、Lua 总耗时 / 脚本 / C、Lua 堆内存（右轴 MB）
- 逐帧 Lua 方法表（self / inclusive / 调用次数）和可选 C++ hook 样本
- 可选 Lua 行热点（COUNT 采样）和原始 CALL/RET 事件流
- 远程执行 Lua（编辑器或 DebugList 片段），支持全局热键
- 保存 / 加载 `.cocosdbg` 录制（含可选窗口预览图）

## 架构

```mermaid
flowchart LR
  subgraph viewer [debugview.exe]
    UI[ImGui UI]
    Client[telemetry_client]
    Injector[injector]
    UI --> Client
    UI --> Injector
  end
  subgraph ipc [Named shared memory]
    Map["Local\\CocosDebugProfiler_v14_pid"]
  end
  subgraph target [Target process]
    DLL[inject_exec.dll]
    Lua[Lua 5.1 VM]
    Cocos[libcocos2d.dll]
    DLL --> Lua
    DLL --> Cocos
  end
  Injector -->|CreateFileMapping + LoadLibrary| DLL
  Client <--> Map
  DLL <--> Map
```

两端通过 `Local\CocosDebugProfiler_v14_<pid>` 通信。协议定义在 [`common/profiler_ipc.h`](common/profiler_ipc.h)：双向命令、心跳、方法字典、256 帧 seqlock 环、可开关的 Lua 事件环、getData 按文件样本。

注入后的主循环挂在目标窗口过程上，以 `Director::drawScene` 为帧边界；远程 Lua 不在 C++ hook 里直接 `pcall`，而是由 Cocos Scheduler 在安全 Lua 上下文中 drain。

## 目录

| 路径 | 作用 |
|------|------|
| [`common/`](common/) | IPC 共享内存布局（viewer 与 DLL 共用）、共享 x86 指令解码 [`common/x86_insn.h`](common/x86_insn.h) |
| [`injection/`](injection/) | 进程扫描、注入、目标进程内 profiler；[`injection/patch_freeze.h`](injection/patch_freeze.h) 在打补丁时冻结其他线程 |
| [`injection/scripts/`](injection/scripts/) | 嵌入的 bootstrap / coroutine 发现脚本 |
| [`debugview/`](debugview/) | Win32 + Dear ImGui + ImPlot 界面；[`debugview/name_pool.cpp`](debugview/name_pool.cpp) 是帧快照的全局字符串池 |
| [`tests/`](tests/) | IPC、profiler 内核、Lua 5.1、录制格式测试 |
| [`third_party/imgui`](third_party/imgui)、[`third_party/implot`](third_party/implot) | UI 依赖 |
| [`build.bat`](build.bat) | 32 位 MinGW 构建入口 |
| [`AGENTS.md`](AGENTS.md) | Codex、Antigravity、Cursor 共享的项目指南 |
| [性能分析技能](.agents/skills/cocosdbg-perf-analysis/SKILL.md) | 找出常驻 Lua 操作、low 帧额外工作和严重卡顿线索，对比复测结果 |

### 外部游戏 Lua 源码

“解密后的源码”指从 YSZT 客户端提取并解密得到的 Lua 源码树，默认目录为 `E:/YSZT_lua_decrypted`，业务逻辑和 UI 分别在 `src/`、`res/` 下。性能分析技能和 `tools/bench_config_load/` 的相关工具沿用 `YZST_LUA_ROOT` 环境变量。

### 离线排查 Lua 开销

```powershell
$perf = '.agents/skills/cocosdbg-perf-analysis/scripts/perf.py'
python $perf analyze cocosdbg_capture_20261214_152253
python $perf inspect cocosdbg_capture_20261214_152253 10485 10486 --method DailyTaskData.isOpenNumDay
```

将示例文件名和帧号替换为实际录制。先读 `build/generated/perf/<录制名>/report.md`。默认筛选至少 90% 帧有新调用的 Lua 方法，并把间隔超过局部中位数 1.5 倍的帧与附近普通帧比较。超过 200 ms 的帧单列。源码根目录可通过 `--source-root` 指定，完整参数和证据限制见[分析口径](.agents/skills/cocosdbg-perf-analysis/references/analysis.md)。

### 构建产物

以下路径由 `.gitignore` 忽略。

| 路径 | 作用 |
|------|------|
| `build/debugview.exe` | 主程序 |
| `build/debug_list/` | 本地 Lua 片段与 `index.txt` |
| `build/generated/` | 嵌入头文件、测试 exe、ImGui 对象缓存 |

## 构建

依赖：

- 32 位 MinGW（`gcc` / `g++`）
- 与本仓库并列的 Lua 5.1.4 头文件与源码：`../Lua_5_1_4/src`
- PowerShell（嵌入 bootstrap / DLL、编译 ImGui 缓存）

```bat
build.bat
```

会依次：嵌入 Lua bootstrap → 编注入 DLL 并再嵌入 → 编 injector → 跑测试 → 链接 `build/debugview.exe`。

ImGui/ImPlot 编成 `build\generated\imgui_obj\*.o`，按时间戳复用。本机旧 MinGW 没有 DirectX 11 SDK，界面使用官方 Win32 + DirectX 9 后端；这只影响 DebugView 自己的窗口，与目标进程渲染 API 无关。

若 `debugview.exe` 正在运行导致链接失败，会改写 `build\debugview_new.exe`。

可选：对**正在运行**的目标进程做 Body 分布 A/B（先注入过的 PID）：

```bat
build.bat ab
build\generated\runtime_ab_test.exe <pid>
```

看 baseline / Lua-C-mixed / coroutines 的 Body、Lua wall、C self。不要只凭代码直觉判断 hook 开销。

## 使用

1. 启动目标 Cocos2d 进程，再启动 `build/debugview.exe`。
2. 在 Target 下拉框选择进程（列表只包含有可见主窗口的进程），点 **Inject and connect**。
3. 点 **Start profiling** 开始采集，默认统计每个 Lua 函数的 self / inclusive / 调用次数。连接时会跳过 IPC 环里上一轮残留帧。
4. 在曲线上单击一帧，查看该帧 Lua 方法表、C++ hook、可选行热点 / 原始事件。
5. **Stop** 只关掉高开销 Lua hook；DLL 仍驻留，之后可以再次 Start。
6. **Run Lua String** 向目标 Lua 状态投递一段脚本；**DebugList** 管理可保存、可热键的片段。
7. **Save now** / **Load recording** 读写 `.cocosdbg`。Stop 时若有缓冲帧，会自动保存一份时间戳文件。

### 界面要点

- **Follow target window**：DebugView 吸附在目标窗口右侧。
- **Pause view**：冻结曲线与选中帧，不影响目标侧是否仍在采集。
- **Capture Lua details**：手动临时打开 VM COUNT 采样，用于行热点；慢帧不会自动开启。
- **Trace Start / Stop**：打开/关闭原始 Lua 事件环（开销明显高于聚合表）。
- **Spike hints**：按设定的 Body 预算标出慢帧。
- DebugList 热键是全局的：即使 DebugView 不在前台也会触发；Windows 会吃掉该组合，目标进程收不到。

### 注入与二次注入

C++ 采集目标在 [`injection/injector.c`](injection/injector.c) 的 `resolve_cpp_hooks()` 里（IPC CAP=24）：

- 必选：`cc.Director:drawScene`（帧边界）；`cc.Renderer:render`（解析失败仍占槽，供 runtime 旁路补洞）
- 解析到才安装：`cc.Scene:render`、`cc.Scheduler:update`、`cc.EventDispatcher:dispatchEvent`、`cc.Renderer:clear`
- 贴图：`cc.TextureCache:addImage`
- 读文件：`FileUtilsWin32:getData`（无导出。从 `FileUtilsWin32::getDataFromFile` 里唯一的 `call` 解析，并要求入口是 `push 4Ch`。空文件名和 `CreateFileW` 失败都跳到同一段 SEH 收尾的唯一 `ret`，prologue 钩子的返回地址替换能罩住）
- 游戏代码（主 exe 特征扫描，无导出）：`PlistManager:addSpriteFrames`

解析顺序：进程内所有模块的 PE 导出（精确 mangled 名 + 模糊匹配）→ 对 cocos 相关模块与主 exe 用 dbghelp 读旁路 PDB。不要 hook `Node::visit` 这类极高频方法。

如果提示目标进程里已经有 profiler DLL，必须先**重启该进程**再注入，不要二次注入。

## 指标含义

Lua 统计窗口严格限定为 `Director::drawScene` 原函数体。CALL / RET / TAILRET 按每个 `lua_State` 独立调用栈记账；时间片互斥记入脚本或 C，**Lua 总耗时 = 脚本 + C**。`lua_resume` / `lua_pcall` / `lua_call` 的进入和返回用来扣掉协程 yield 后的等待，并把空栈上的 VM 开销记入 C。跨帧调用不切栈，只按当前 drawScene 窗口裁剪。

| 名称 | 含义 |
|------|------|
| DrawScene / Body | 这一次 `drawScene` 函数体耗时 |
| DeltaTime | 这次 `drawScene` 开始到下一次开始：body + present / vsync / idle。有 vsync 时会贴在 16.67/33ms；Body 变慢出现在**同一帧**的 DeltaTime 上 |
| render | `cc.Renderer:render` 的 submit。没解析到符号显示 not installed；解析到但 0 次调用说明 export 不在提交路径上 |
| Lua 总耗时 (`lua_cpu_ms`) | 窗口内脚本 self + C self，由构造相等。并行多 `lua_State` 时是求和，可以大于 wall |
| Lua 脚本 | 影子栈顶为 Lua / main 的独占时间 |
| C | 从 Lua 调进去的 C 函数独占时间，加上 `lua_pcall` / `lua_call` / `lua_resume` 空栈上的 VM 开销。不含 drawScene / Renderer 等 C++ hook |
| Lua wall | 所有 Lua 线程执行区间的并集，包含这些区间内的采集开销；不能直接当作纯业务耗时 |
| Lua outside | 上一帧 drawScene 结束到本帧窗口打开之间的 Lua，不进总耗时 |
| inclusive | 含同一 `lua_State` 的嵌套调用 |
| self（方法表） | 不含子调用 |
| 行热点 | 每 4000 条 VM 指令一次 COUNT 采样；毫秒按最近采样行归因，可能覆盖后续调用，不是精确逐行计时 |

协议里 `lua_frame_index` 与 `render_frame_sequence` 分开传输，不要假定严格一一对应。

### Lua 计时实现

- [`injection/lua_profiler.c`](injection/lua_profiler.c) 维护每协程影子栈、单调逻辑时钟和帧内累加器。普通返回、异常展开、帧末结算共用一套 inclusive 结算；异常退出保留已执行时间，但不增加正常返回次数。
- 每次 hook 在解析元数据前截断上一业务时间片，采集完成后重新计时。self / inclusive 扣掉显式 hook 处理区间，但仍受计时器、VM 调用 hook 的边界成本和系统调度影响；`lua_cpu_ms` 是累计经过时间，不是操作系统 CPU 周期统计。
- [`injection/lua_profiler_vm.c`](injection/lua_profiler_vm.c) 通过公开 Lua API 管理弱表：协程弱值不阻止 GC，函数弱键缓存避免地址回收复用后的错误命中。函数名称在首次遇到时解析；匿名 C 函数的缓存另外区分调用者，C 函数标识还包含原生函数地址。
- 弱表写入可能分配 Lua 内存，使用受保护调用捕获错误，避免 Lua longjmp 穿过采集锁。缓存写入失败可以重试，不把观察器错误传给业务调用。Lua 来源标识还包含完整 source/name 的指纹，避免显示路径截短后误合并。
- 已有协程在首次 resume / call 时自动接入，不遍历 VM 私有 GC 链。帧边界清理已回收协程并复用槽位，Stop / 行采样开关也会检查弱引用。
- 每协程方法表按需增长；采集连接共享 16384 项字典，IPC 每帧最多输出 4096 个具名条目。诊断区分字典满、单帧明细满、栈深限制、分配失败和无法解析。进入帧总量但未被具名条目覆盖的 self 耗时按 Lua/C 汇总到 `<unattributed Lua>` / `<unattributed C>`；汇总行没有真实调用次数或调用峰值。
- 正常返回次数只统计 RET / TAILRET；VM 空栈预算是合成 `[C]:<vm>` 项，没有真实调用次数，其 inclusive 等于 self。Lua 方法按源码位置和解析名称聚合，共用定义的闭包实例可能合并。

本地回归覆盖异常、深层 pcall、尾调用、跨帧、yield / resume、GC、函数缓存、方法容量和元数据开销隔离。可另跑名称缓存基准（同一计时内核，比较缓存开关，不代表游戏实际提速）：

```bat
build\generated\lua_profiler_lua51_test.exe --benchmark
```

## 通信协议

定义：[`common/profiler_ipc.h`](common/profiler_ipc.h)

| 项 | 值 |
|----|----|
| 映射名 | `Local\CocosDebugProfiler_v14_<pid>` |
| magic | `0x42444343`（`CCDB`） |
| 版本 | 14 |

Viewer 先 `CreateFileMapping` 并写入注入配置（Lua state、drawScene 地址、bootstrap 脚本、dump 目录等），再把 DLL 写到 `%TEMP%\cocos_debug_profiler_<pid>_<tick>.dll` 后 `LoadLibrary`。DLL 打开同一映射，安装 hook，把帧写入环形缓冲。

常用命令：`START` / `STOP` / `CLEAR` / `DETAIL_CAPTURE` / `RUN_LUA` / `TRACE_START` / `TRACE_STOP` / `SHUTDOWN`。Viewer 掉线时，正在录制的 DLL 会自行 STOP。

magic 或版本不一致会直接拒绝连接，不读旧协议。

## 持久化格式

### 录制 `.cocosdbg`

- magic：`CCDBREC1`（8 字节）
- 当前写入版本：9；支持读取版本 5 至 9
- 默认文件名：`cocosdbg_capture_YYYYMMDD_HHMMSS.cocosdbg`
- 接收队列和录制历史不再按 10,000 帧滚动淘汰。Stop 会在自动保存前取完积压帧。帧数据保存在内存中，长时间录制请注意 32 位查看器的可用内存，必要时分段录制。
- 内容：帧快照（Lua 方法、C++ hook、行样本、可选 trace 事件）以及窗口预览图

读写实现：[`debugview/recording_io.cpp`](debugview/recording_io.cpp)

### DebugList

目录：`debugview.exe` 同目录下的 `debug_list\`。

- `index.txt` 首行：`CocosDebugList 2`
- 每行：`id<TAB>filename<TAB>hotkey<TAB>显示名`
- 每条脚本一个 `.lua` 文件

未注入时也可以编辑；**Run** 需要先 Inject and connect。

## 目标约束

- **仅 32 位** Windows 进程（构建与注入都是 `-m32`）
- 需要能解析 `cocos2d::Director::drawScene`（导出表或同目录 PDB；引擎可在 `libcocos2d.dll` / 改名 DLL / 主 exe）
- Lua 5.1 或 LuaJIT 2.x：扫描 `global_State` / `lua_State`（LuaJIT 走 mainthref），hook `lua_sethook`、`lua_resume`、`lua_newthread`；LuaJIT 录制时会 `luaJIT_setmode(ENGINE, OFF)` 以便 hook 生效
- 远程 Lua drain 依赖 `cc.Director:getInstance():getScheduler()`
- 列表里只出现有可见根窗口的进程；无窗口后台进程不会显示

换引擎、换 Lua 版本或把 Cocos 静态链进非标准模块时，需要改符号解析，而不是只改 UI。

## 测试

`build.bat` 默认会跑：

| 测试 | 覆盖 |
|------|------|
| `tests/ipc_selftest.c` | 共享内存映射、字典、帧 seqlock、事件、命令 |
| `tests/lua_profiler_core_test.c` | 调用栈、self/inclusive；恒等式 总=脚本+C；空栈 VM；窗口外排除；单线程 wall≈cpu |
| `tests/lua_profiler_lua51_test.c` | 真 `lua_pcall` / `lua_call` 嵌套、kind 拆分、出错展开 |
| `tests/lua_profiler_host_dll_test.c` | 在独立进程中加载指定的 32 位 Lua DLL，验证反复启停、协程回收和 VM 关闭 |
| `tests/recording_io_test.cpp` | `.cocosdbg` 往返与旧版本拒绝 |

设置 `COCOS_DEBUG_TEST_HOST_LUA_DLL` 为目标 `liblua.dll` 的绝对路径后运行 `build.bat`，可附带运行 DLL 集成测试，无需启动游戏。

`tests/runtime_ab_test.c` 不进默认构建，需要 `build.bat ab` 且目标进程已在运行。

## 本地辅助工具

`build/` 下还有不参与正式构建的一次性扫描源码，需自行传入目标：

```bat
build\dump_lua_exports.exe <pid|process.exe>
build\find_undump.exe <pid|process.exe>
build\xref_undump.exe <pid|process.exe>
```

没有默认进程名。
