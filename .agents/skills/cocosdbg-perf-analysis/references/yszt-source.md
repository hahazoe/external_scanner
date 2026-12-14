# 原始征途源码映射

1. 从 `methods.csv` 复制完整方法名。示例 `[string "app/scene/SceneCharacter.luac"]:7296:Lua:updateFlyMountDisplay#…` 对应候选 `E:/YZST_lua_decrypted/src/app/scene/SceneCharacter.lua`。`res/` 下的 UI 文件按相同相对路径找。C 方法需要原生符号或 Lua 调用点。
2. 区分安装目录 `E:/YSZT` 与明文目录 `E:/YZST_lua_decrypted`。录制可能带 `config/Patch/src/` 热更路径。优先核对实际加载版本、同名函数和附近上下文。磁盘当前内容可能晚于录制。
3. 优先按函数名和模块定位，再核对记录的定义行和行采样。不同版本会移行，哈希或地址也可能变化。报告区分录制行号与当前明文行号。提供源文件链接和可验证的逻辑证据。
4. 找不到同版本源码时保留符号与动态数据，并标出缺口。单纯性能分析不涉及重新解密、修改源码或覆盖安装目录。

```powershell
rg -n 'function .*updateFlyMountDisplay' E:/YZST_lua_decrypted/src/app/scene/SceneCharacter.lua
```
