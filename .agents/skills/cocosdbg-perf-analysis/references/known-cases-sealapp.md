# sealapp 历史耗时案例

以下数据只对应当时的版本和操作。录制、源码和采集口径发生变化时，重新验证。用历史特征选择待查方法，避免直接套用历史因果结论。

## 近期复测项目

| 业务 | 关注方法 | 必须核对 |
|---|---|---|
| 功勋刷新 | PackageData.checkOfficialOperationRemind、TitleData.selectMerit、getCurrentMeritId、getMeritShow | 同帧重复次数、深拷贝与排序，缓存对配置变化是否失效 |
| AI 动作 | AIData.addAICharacter、updateAIAnimationPreload、C.Action、C.getAnimationByPlist | 触发帧和后续队列帧一起看。峰值与累计成本分开，检查资源就绪前的行为 |
| 充值红点 | RechargeData.getPermanentChargeCfg、permanentChargeCfg、TimelimitGameData.hasRedDiscount | 调用次数与实际解析次数分开。按区服、缓存命中和切区分组 |
| 飞行坐骑 | SceneCharacter.updateFlyMountDisplay、ensureFlyMountCloneRoot、C.onRide | 按角色更新次数归一化。区分无坐骑、隐藏、切换和实际克隆更新。onRide 的父调用需另证 |

## C1. 队伍邀请列表的残留 `dump()` —— 阶段性尖刺头号成因

> **状态：已于 2026-09-18 修复并在 173501 录制中验证消除。**
> 验证判据：`dump_` / `dump` / `msg_format_indent` / `print_field` / `[C]:print` /
> `[C]:traceback` / `[C]:sort` 以及整个 `UITeamInvite*` 家族在 173501 里**零命中**；
> 同阈值（body≥20ms）下 dump 链尖刺从 20 帧降到 0，问题帧占比 3.20% → 1.85%。
> 后续录制若再次出现这些方法，说明是**新引入**的同类残留，按本节判据重查。
> （本节内容保留作为"残留调试打印"这一类问题的判据模板。）

**判据（数据特征）**

- `[string "cocos/cocos2d/functions.luac"]:61:Lua:dump_` 的 `self_ms > 1ms` 只在少数帧出现，
  且**这些帧的 `base`（该帧内其他方法在全部帧中的活跃帧数）里 `dump_` 的 base ≈ 尖刺帧数**
  （例如 20/969）→ `dump_` 只与尖刺同源。
- 每次命中**调用数完全恒定**：12 次 `functions.luac:52 dump`、223 次 `:61 dump_`、
  126 次 `text_format.luac:42 msg_format_indent`、474 次 `text_format:44 print_field`、
  1200 次 `text_format:73 write`、2833 次 `[C]:tostring`、12 次 `[C]:traceback`、259 次 `[C]:print`。
  恒定性说明打印的是同一种固定结构（N 个队员 × 3 次 dump）。
- `[C]:tostring` 的 inclusive **包含** `text_format.luac:71 msg_format` 的 inclusive，
  且两者调用数相等（12）→ 被 dump 的值里有 protobuf message，其 `__tostring`
  展开成整段 text_format 文本（invariant 见 [推断] 一节）。

**根因与位置**

- 打印点：`app/gui/UITeamInviteList.lua:354 dump(mem)`、`:357 dump(g_GameData:getMyCountry())`、
  `:363 dump(color)`（都在 `:345 refreshChar` 内）。同函数 346/353/356 行的
  `print("yx -- ...")` 已被注释 → 典型的"清 print 漏删 dump"。
- 触发源 1（定时器，约 11/20 帧）：`app/gui/UITeamInvite.lua:26`
  `self:registerTickEvent("lowUpdate",1,handler(self,self.onMemUpdate))`
  → `UIPanel:registerTickEvent`(`UIPanel.lua:711`) → `GameData:addTickEvent`(`GameData.lua:729`)
  → `GameData:update`(`:794-818`) 按 serverTime 每秒回调 → `onMemUpdate`(`UITeamInvite.lua:93`)
  → `refreshAllMem`(`:139`)。
- 触发源 2（网络消息，约 8/20 帧）：`DataManager:dispatchMsg`(`DataManager.lua:367`)
  → `TeamsData.luac:1831` → `UITaskTraceDlg.luac:1536 refreshTeamMem` → `refreshAllMem`。
- 两者叠加 ⇒ 间隔 CV ≈ 0.85，**不是固定周期**，所以表现为"阶段性"而非规则抖动。
  想找固定周期定时器（第 3 步的 CV 扫描）在本案会落空，别据此排除。

**为什么贵**

`cocos/cocos2d/functions.lua:52-107` 的 `dump()`：`debug.traceback`（每次一次，
实测 ~110µs）+ 每个键一次 `string.format`/`tostring` + 带 `tostring` 比较器的 `table.sort`
+ 每行一次 `print` + 建 keys/values 两张临时表。

**量级（164046 录制实测）**：20/969 帧（2.1%）命中，占全部掉帧（40 帧）的 50%、
`body>=25ms`（29 帧）的 20 帧；每帧多烧 24.1ms body；单帧 `refreshChar` incl 12–43ms；
合计 +481ms body / +443.6ms lua_cpu。

**修法**：删三行 `dump()`（唯一必需改动）；`refreshAllMem` 从 1s 全量 tick 改脏标记驱动。

**次生开销**（删 dump 后仍存在）：`Config/MapConfig.luac:5924 getMapNameByMapId`
（O(n) 扫配置表，4 次/帧 × 0.57–1.13ms）由 `UITeamInviteList:94 updateMapInfo` 调起。

---

## C2. `PackageData` 线性扫描 + 被 patch 的全局 `tonumber` —— 单帧 70–90ms

**判据**：`app/data/PackageData.luac:394 getObjectThisIDByBaseID` 单帧 114 次调用
（self 6.7–7.5ms）、`:922 GetObjectNumByBaseId` 12 次；同帧
`E:/YSZT/config/Patch/src/main.luac:266:Lua:tonumber` 9400+ 次（self 5–6ms），
`[C]:lua_old_tonumber` 与之等次数。行采样热点固定在 `main.luac:267`/`:275`
（patch 的 tonumber 包装体）与 `PackageData.luac:396`。

**调用链**：`CountryData.luac:726` → `PackageData:394`。
**修法**：`baseId → objectIndex` 建索引；调用方 `local tonumber = tonumber` 取原始函数。

---

## C3. 帧体内未覆盖的耗时

历史上出现过帧体变慢而 Lua、Scene 和 Renderer 相对平稳的情况。先查 Scheduler、贴图、事件分发与文件读取。阶段可能嵌套，不能对帧体逐项相减。呈现等待、调度及未覆盖的 C++ 工作都需要单独验证。hook 次数低不足以排除采集成本。

## C4. 相关系数在不同录制中会变化

同批历史数据中，帧间隔和 Scene 耗时的相关系数从 0.076 到 0.979。先按阶段拆分并排查离群值，再看有多少慢帧同时出现该信号。

## C5. Scene 阶段变慢

173501 录制中有 27 个高 Scene 耗时帧，Scene 合计 1860.2 ms，帧体合计 2031.7 ms。典型尖刺 Scene 56–136 ms，Renderer 1.8–4.6 ms。大于 0.5 秒的尖刺间隔中位数 1.321 秒。没有发现稳定覆盖这些帧的稀有 Lua 方法。

可复查节点遍历、Label 布局、角色更新与子节点排序。Renderer 调用次数相同无法证明绘制量相同。仅凭耗时比例无法判断 CPU 或 GPU 瓶颈。若复测需要记录节点数，需控制统计本身的开销。

## C6. 角色实体首次创建同步加载 —— 单次 11.5–45ms

**判据**

- `[C]:createEntity` `max_self` 高（45.01ms）而 `started` 极小（全录制只有 **9 次**）→
  典型"单点尖刺"，不是高频分摊。
- 同帧调用链（`incl` 闭区间嵌套，实测）：
  `GameScene.luac:120 update` → `SceneManager.luac:1336 update` →
  `SceneNpc.luac:259 refreshPresentation` → `:331 createEntity` → `[C]:createEntity`。
  seq=3265 实测：45.94 ⊇ 45.82 ⊇ 45.01。
- **单帧只调一次也能烧 45ms**（`calls=1`）→ 个数类预算挡不住，必须降单次成本。

**根因**：`app/scene/SceneNpc.lua:331 M:createEntity` 里
`self.m_character = sealp.cCharacterExt:create()`
然后 `self.m_character:createEntity(objType, thisId, bodyid, headid, weaponl, weaponr,
hairColor, coat, shadow, cloakId, ...)`（NPC 分支在 `:399`，HumanNPC 分支在 `:390`）。
C++ 侧按整套造型参数（体型/头/武器/披风/骑乘）同步装配，各部件贴图与骨骼**首次使用时
同步加载**，不同造型不共享缓存 ⇒ 单价 11.5–45ms（差 4 倍 = 首次部件数不同）。
`refreshPresentation` 在 `g_GameScene:getSceneLoaded()` 后逐实体创建，同帧多个就串行累加。

**已有机制（别重复发明）**：`SceneManager` 的创建循环用
`g_GlobalConf.MaxEntityCreatePerFrame` 卡每帧**个数**
（`SceneManager.lua:1405 / 1442 / 1464 / 1503`；掉落用 `MaxEntityDropCreatePerFrame`；
Pet 若是 `SceneDropItem` 时放宽到 `×3`，见 `:1498`）。
`SceneManager.lua:2343-2355` 有一段被整块注释掉的「分帧创建」循环，说明这块改过一轮。

**修法**：① 造型资源预热；② 预算由"个数"改"耗时"（每帧给创建留 4ms）；
③ 屏外实体延后创建（`NpcScreenManager` 已有 detach 概念）；④ 部件级缓存池。

---

## C7. FXManager 按需加载 shader —— 单次 10.5ms

**判据**：帧内出现
`FXManager.luac:45 apply → :154 createState → :568 loadProgram → :558 _shaderFileExists ×2`
→ `[C]:fullPathForFilename self 10.49ms`（全录制只 34 次调用、单次最高 10.49ms）。
`FXManager.luac:572-573` 对 vs/fs 各做一次存在性检查。

**修法**：`_shaderFileExists` 结果按文件名缓存（进程内不变）；shader 预编译。
`loadProgram` 调用点分散在 `GameScene:2535`、`SceneDynamicObj:894`、`UILogin`、
`UICreateRole2:2280` 等十余处，建议收敛成按 key 缓存的统一入口。

---

## C8. 可交互 NPC UI 与 `getServerTime` —— 基线固定成本

**判据**：`UIInterctiveNpc.luac:61 Update` / `:73` / `:86` / `:152` 与
`InteraCtiveNpc.luac:44/48/79` 只在 259/1893 帧活跃，却覆盖 26/27 个渲染尖刺（96%）。
这是**覆盖率视角**（`periodic_coverage.py` 的 C 段）才能看到的信号，
稀有度视角看不到。注意区分：这些是"场景内容相关"的伴生信号，不等于成因本身。

`[C]:getServerUTCTime` / `Util.luac:306 getServerTime` 每帧各 12.2 次、
单次 3.4–4.9µs，合计约 0.10ms/帧。

**行采样第一名**：`UIFolderData.luac` 479 samples + `UIManager.luac` 285 ≈ 全量 44.5%，
其中 `getPanelName`(`:657-665`) 单独 416、`getPanel`(`:632-661`) 约 302。
miss 级联判据仍然成立：`getPanelName` 243675 次 ≈ **1.96 ×** `getPanel` 124141 次。

**C 调用占比**：`lua_c_self 0.967 / lua_cpu 2.850 = 33.9%` —— 三分之一的 Lua 时间在 C 调用里；
大头是 `[C]:<anonymous>` 646.6 次/帧、`(for generator)` 311.2、`type` 176.6、`format` 129.0，
单次 0.2–0.6µs 但合计 0.40ms/帧。

---

## [推断] protobuf message 的 `__tostring` 触发 text_format

**依据**：`[C]:tostring`(incl) ⊇ `text_format.luac:71:format`(incl)，两者调用数相等（12）；
`protobuf.luac:604:Lua:<anonymous>` 夹在二者之间（20 帧累计 incl 164.05ms）。
**无法直接阅读**：`protobuf.lua` 不在 `E:/YZST_lua_decrypted` 中，`protobuf.luac:604` 源码拿不到。
**验证方法**：在 `dump()` 里临时加 `if type(v)=="userdata" then print(debug.traceback()) end`；
或下次录制开启 trace 事件流后用 `trace_analysis.py` 直接读 `text_format` 的调用方。
