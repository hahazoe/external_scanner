# 从录制符号查到可改的 Lua 操作

## 解密后的源码

`--source-root` 优先，其次为环境变量 `YZST_LUA_ROOT`，默认 `E:/YSZT_lua_decrypted`。这是解密后的客户端源码根目录，包含 `src/` 和 `res/`。Lua 虚拟机源码和安装目录另有用途。性能分析只读取录制和已有明文。

| 录制中的路径 | 当前源码候选 |
|---|---|
| `[string "app/scene/SceneNpc.luac"]:977:Lua:run#…` | `src/app/scene/SceneNpc.lua` 的 run 定义 |
| `E:/YSZT/config/Patch/src/main.luac:290:Lua:time#…` | `src/main.lua` 中的 os.time 赋值 |
| `res/…/View.luac` | `res/…/View.lua` |
| `containers.luac` | 在 src、res 中按文件名查找，唯一命中时仍须核对模块 |

1. 从 CSV 复制完整符号，保留后缀。定位优先看当前同名定义是否仍在录制行。文件内仅有一个同名定义但行号已变时，分别给出两个位置。缺失、截断、匿名、重名或热更版本未核实时，明确说明限制。
2. 自动提示只做有界文本查找，从定义下一行起看至多 200 行，在缩进回退、长字符串或嵌套函数处停止。没有提示也要读源码。判断重复查询须检查条件分支、循环次数、状态能否在中途改变及 getter 副作用。避免把普通局部变量或对象生命周期误判为缓存机会。
3. 对 low 帧独占候选，脚本从峰值帧含子调用增量前 40 项里查找同名调用，最多列两个定义行吻合的调用点。可能存在同名方法、动态派发、回调、递归或别名。核对接收对象和实际条件，必要时用 `rg` 在整个模块寻找其他调用点。
4. `inspect --method File.method` 可传完整符号，逐帧展示独占、含子调用、次数、未退出数量和对应行记录。trace 只报告同一帧、同一 OS/Lua 线程、事件连续且深度相邻的直接调用。遇到失步、丢事件、跨段或缺少父栈，不能据缺席否定某条路径。行采样和函数定义行都不能证明某条语句的精确成本。

## 一次回查示范

若通用函数 `main.time` 在低帧突增，先在同帧入口里找到调用 `os.time` 的业务函数，再查前后正常帧和其他独立慢帧。下面示例的帧号仅适用于示例录制。

```powershell
$perf = '.agents/skills/cocosdbg-perf-analysis/scripts/perf.py'
python $perf inspect cocosdbg_capture_20261214_152253 7881 10483 10485 10486 --method main.time --method DailyTaskData.isOpenNumDay
rg -n 'isOpenNumDay|os\.time\(' E:/YSZT_lua_decrypted/src/app/data/DailyTaskData.lua
```

若开服日期在循环内重复转换，可核对是否能只缓存开服当天的零点，当前服务器时间仍逐次读取。切服、时间修正和时区变化均需验证。不能仅凭同帧次数相等认定全部调用来自此处，更不能直接替换全局时间函数。
