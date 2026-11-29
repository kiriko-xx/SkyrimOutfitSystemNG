# 测试战役总结：1.5.93 – 1.5.116（全部废弃）

- 撰写日期：2026-11-29
- 基线：`main` = `a29a368` = tag `v1.5.92`（发布版本，本节所有内容不影响它）
- 战役分支：`fix/rapid-random-1.5.93`（24 个提交，candidate 链 `a6bcf6d`(1.5.93) → … → `8d2058a`(1.5.116)）
- 处置：**整个候选链标记为废弃分支** `abandoned/test-campaign-1.5.93-1.5.116`，终点打 tag `abandoned/test-campaign-1.5.116`
- 起因（用户硬指标）：快速选择窗口连按 R 1000 次不崩，且幻化真生效

---

## 0. 一句话结论

**没有找到"某个指针被提前释放"的 UAF，也不需要找了。** 24 个版本把原因逼到了两件互不相关的事实上：

1. **幻化这条路必然让引擎造出玩家没穿的装备的几何。** 不论是我们事后贴克隆（1.5.92–1.5.113），还是让引擎在自己的 pass 里直接造幻化件（1.5.114–1.5.115），都会发生"真实几何替换"这个动作。
2. **引擎的模型库在同一会话内不归还这些几何。** 每个**不同的**幻化件常驻约 4.8–12 MB（`BSModelDB` 只给 `Demand()`，没有 purge 接口；崩溃时进去的 `RELEASE_QUEUE_SIZE = 2` 就是那个待释放队列）。

⇒ "连按 R 1000 次"实际是在一局里把 1000 件不同装备的几何全造一遍。真实数据（`兼容参考\OutfitSystemData.json`：531 套 / 2505 条条目 / **1973 个不同的件**）全看一遍约 **9.5 GB**；基线内存已经 20 GB 量级，撞顶即崩。崩溃点随耗尽程度漂移（0CEE250 / 150A3B7 / 1509046 / 0D384DE / 0D1EEFE / EngineFixes tbbmalloc 非法 free），这正是为什么 12 个版本的"修崩点"全部无效——**崩点不是原因，是受害者**。

**唯一有交付价值的产物是 1.5.116 的内存预算闸门**（按字节算预算，超限该槽露原版真甲 + 写正式存档 + 弹窗提示重启）。其余 23 个版本是取证，不是修复。

---

## 1. 版本时间线（假设 → 改动 → 实测 → 判定）

| 版本 | 当时的假设 | 改了什么 | 实测结果 | 判定 |
|---|---|---|---|---|
| 1.5.93 | 连按太快，重建叠加 + 共享幻化模型被单槽提前释放 | 重建限速（RebuildGapMs）、共享释放守卫 | 不再立刻闪退，但连按几十~几百次后冻屏 | 假设不成立（1.5.94 探针证明是同族闪退，不是死锁） |
| 1.5.94 | 冻屏是死锁 | 卡死探针（每步打点） | 0 条 `has been inside … for more than` | 死锁假设判死 |
| 1.5.95 | 重建风暴 + CommunityShaders LightLimitFix 共犯 | 每次重建编号 + RebuildGapMs 可设 | 四组对照（gap90/1000 × LLF 开/关）**全崩**；关 LLF 照样崩，gap=1000 停手 9 s 后仍崩 | 两个假设同时判死 |
| （数据实验）空幻化 500 套 | 幻化件写入本身是否有害 | 500 套 `armors: []` 的 JSON | 2035 次重建、每次 3 ms、**不崩**、内存平 | 不换几何 ⇒ 不崩（关键对照） |
| 1.5.96 | 在渲染回调里重建导致相位错 | 菜单路径重建改走主线程任务（SKSE task） | 转交日志 **0 条**：SMF 窗口体本来就在主线程；仍崩同族 | 线程假设判死 |
| 1.5.97 | 线程对、但帧内位置错 | 菜单窗口体标记为渲染回调，重建改到帧边界 | deferred 250 条、重建确实走 SKSE 任务，仍崩在 #318 内部 | 帧内位置假设判死 |
| （数据实验）关 hdtsmp64 / AutoResetSMP 开 | Faster HDT-SMP 是共犯 | 改名 DLL / 开 SMP 复位 | 不加载照样崩（崩点变 tbbmalloc 非法 free）；复位开着同站点崩 | SMP 无罪（两次独立证伪） |
| 1.5.98 | 我方克隆归属不干净（多槽共享一个 clone） | 重建后回读两个双足的 partClone 快照 | kept 中位 0、共享行 0 | 克隆归属干净 |
| （数据实验）PAD 关 | `slot.item` 写回真甲造成账本不一致 | ProceduralArmorDamage=0 | 仍崩 | 写回真甲不是必要条件 |
| 1.5.99 | 重建节奏太快 | 菜单自有节奏 MenuRebuildGapMs | 第 1 轮 686 次崩；第 2 轮 PureEngineRebuild=1 跑 1888 次、每次 1 ms、**不崩** | 限速路线判死；纯引擎重建无害 |
| 1.5.100 | 崩的是我方克隆的 UAF | 重建后永久持有全部双足克隆 | **止住了崩溃**，但内存 13→14 GB、单次重建涨到 99 s、整机冻死 | 方向对、做法不可交付（无界持有） |
| 1.5.101 | 只需在切换窗口内持有 | 只持重建前被位移的那一套，按 1 s / 3 s 释放 | 持有峰值仅 58–67 个，仍在 #118 崩 | 窗口持有无效 |
| 1.5.102 | 没抓到"被顶掉"的那一份 | 把被顶掉的克隆纳入同一批持有，1 s / 10 s | 仍崩；10 s 窗口几乎零释放也崩 | 释放时机轴判死 |
| 1.5.103 | 没抓到"本次 attach 新建"的那一份 | attach 后立即持有 | 仍崩 #514；`the pass just attached for` **0 条** —— 探针空转 | 探针抓取时刻错误（见 §4.2） |
| （数据实验）onepiece500 | 损伤是否按件数累积 | 500 套各 1 件真实护甲 | 568 次重建崩 | 当时判"按次数"（后被 samepiece/cycle20 修正为"按不同件"） |
| 1.5.104 | 连按的中间态没必要重建 | debounce（MenuSettleMs=350） | 79 条 `waits`，`coalesced` 全是 1（一次都没合并），崩 #79 | debounce 无效，且白加 350 ms 延迟、手感变差 |
| 1.5.105 | 每次重建有固定泄漏 | 每次重建后打印进程 private bytes | 824 次、21.0→25.5 GB，逐次增量正/负/零混合 | 当时误判"无单调泄漏"；真相是"按不同件常驻"（§4.1） |
| （数据实验）samepiece500 / cycle20_500 | 成本究竟按什么量 | 500 套同一件 / 500 套只循环 20 个件 | 同件：1826 次重建、**−714 MB**、不崩；20 件：1933 次、+964 MB（前 15–30 轮涨完就平）、不崩 | **成本 = 每个不同的件**（决定性实验） |
| 1.5.106 | 引擎可能已经把槽位建好了，我们再建一次是重复 | 贴件前探测槽位占用 | built 3072 槽（被误读成几何，实为 `slot.part` 模型记录）、worn 0 | 读错字段，结论作废 |
| 1.5.107 | 被顶掉的克隆到底谁拿着 | 引用计数 + 节点树归属探针 | Owner 明细 **0 条**；6777/6777 条槽位行是 `clone 0` | 探针没接上：几何是引擎在 pass 返回后收尾才造 |
| 1.5.108 | 读者寿命长，按轮次持有即可 | 重建结束时按轮次持有（默认 64 轮） | 449 克隆、20.9→35.6 GB、崩 #354；289 次释放中 143 次 ref>1 | 读者跨 64 轮存活 ⇒ 持有轴判死 |
| 1.5.109 | 克隆还挂在父节点上，摘下来就没人读 | 重建前 DetachChild 摘链 | 2414 个全摘、never had one = 0，仍崩 #332 | 摘链轴判死（与持有同 RVA、同阈值量级） |
| （数据实验）关 FreeClimb | FreeClimb 是共犯 | 禁用该 mod | **15 次重建就崩**（更早） | FreeClimb 无罪 |
| 1.5.110 | 损伤来自"藏真甲"还是"挂克隆"，未知 | 二分开关 SkipAttach / SkipHide | 只藏不挂：3549 次、8 ms、内存平、**不崩**；只挂不藏：440 次崩、**+34.3 MB/轮** | 有害动作 = 反复造新几何；藏真甲无害 |
| 1.5.111 | 按件缓存克隆，切换只重挂 | CloneCache（LRU 128）+ 重挂槽位 | 命中 2%（24/1180）、内存照涨、崩；画面：SMP 拉面条 / 旧件不刷新 / 模型消失 | 缓存不可行：绕过引擎收尾就没通知 skee/SMP |
| 1.5.112 | 谁扣着旧克隆，未知 | Refs 探针：ref 计数 + 槽位 + 场景图可达性 | 每代 ref 4..6、槽位 0、场景图 0 可达、3–5 个外部持有者 | 旧几何已下树但仍被外部攥着 |
| 1.5.113 | 外部持有者是谁，未知 | 逐项归因（Owner 行 + RTTI 类型名） | 644 条：ref 4/5/6，外部持有恒 3/4/5，槽位 0、父 none | 持有者在双足与场景图之外（SMP/skee/渲染器/模型库） |
| （数据实验）ctrl-native | 引擎自己造几何是否干净 | SkipHide=1 + SkipAttach=1 连按 | 未崩，但双足与穿戴一致、引擎无事可做（8 ms、−8 MB） | **无效对照**（空双足，见 §4.4） |
| 1.5.114 | 事后贴克隆是问题，让引擎自己造 | 钩子判定改三态，pass 内替换 ARMO | 490/490 条 attach 行都是"引擎自造"；2116 件 / 231 轮；**+10,195 MB ≈ 4.8 MB/件**；仍崩 +150A3B7 | 我方贴件不是原因 |
| 1.5.115 | 需要按"不同件"量化成本 | 默认 NativeSubstitute=1；Memory 行按不同件计成本；24 GB 后每 1 GB 报警 | distinct 7→688；+8,046 MB；换场景（cellchange）**不回落**，涨到 28.8 GB 崩 | 引擎无释放接口，清不掉 |
| 1.5.116 | 既然清不掉，就限总量 | 内存预算闸门（BudgetMb 4096 / RamPercent 85）；超限该槽露原版 + 写正式存档 + 弹窗 | 已交付，**未实机验证** | 唯一建议保留的产物 |

---

## 2. 已判死的假设轴（不要再走一遍）

| 轴 | 试过的版本 | 证伪证据 |
|---|---|---|
| 重建频率 / 限速 | 1.5.93、1.5.95、1.5.99、1.5.104 | gap=1000 崩、停手 9.3 s 后崩、debounce 一次都没合并仍崩；纯引擎 1888 次 1 ms 不崩 |
| 帧内相位（线程 / 回调 / 帧边界） | 1.5.96、1.5.97 | 转交日志 0 条（本来就在主线程）；改到帧边界后仍崩在重建内部 |
| 第三方 mod 共犯 | LightLimitFix、Faster HDT-SMP、FreeClimb、AutoResetSMP、PAD | 逐个关掉/改开，全部照样崩（FreeClimb 关掉更早崩） |
| 我方克隆归属 / 生命周期 | 1.5.98、1.5.100–1.5.109、1.5.112、1.5.113 | 归属干净；永久持有能止崩但不能交付；窗口持有 / 64 轮持有 / 摘链全部同 RVA 崩；外部持有者恒 3–5 个且从不放手 |
| 绕过引擎收尾、自己写槽位 | 1.5.111 | 命中 2%、内存照涨、画面坏（SMP 拉面条、旧件不刷新、模型消失） |
| 反复贴克隆是问题 | 1.5.114、1.5.115 | 引擎自己在 pass 里造同样涨 4.8 MB/件、同样崩 |
| "每次重建固定泄漏 N MB" | 1.5.105 的初判 | samepiece500 净 −714 MB、cycle20 只在前 30 轮涨 ⇒ 不是每轮漏，是每个**新件**永久占一份 |

---

## 3. 崩溃点全集（都是受害者，不是原因）

| RVA | 指令 | 判型 | 出处 |
|---|---|---|---|
| SkyrimSE+0CEE250 | `mov eax,[rbx+8]` | 字符串池垃圾桶项 / 堆损坏；栈多经 hdtsmp64 renameTree(ActorManager.cpp:731/742) ← doSkeletonMerge(:698/676) ← addArmor(:843) ← ArmorAttachEvent | 1.5.93–1.5.97、1.5.103、1.5.107、1.5.110 SkipHide、1.5.112、1.5.113 |
| SkyrimSE+150A3B7 / +1509046 | `mov rcx/rdx,[rax+0x70]` | 延迟释放队列排空 / 视锥裁剪，读已销毁对象 | 1.5.95 三份、1.5.111、1.5.114、1.5.115 |
| EngineFixes+0xF067F | `xchg [rsi+0x10],eax` | tbbmalloc `freeOwnObject` 非法 free（指针不属该池） | 1.5.97 关 SMP 组 |
| SkyrimSE+0D384DE | `movss xmm4,[r8+0x30]` | 读死节点的 NiTransform（0x34 布局） | 1.5.108、1.5.109 |
| SkyrimSE+0D1EEFE | `lock xadd [rcx+8],eax` | 对死节点减引用计数，rcx=0xFFFFFFFF | 1.5.109 关 FreeClimb |
| SkyrimSE+0D1D9E6 | `call [rax+0x150]` | 虚调用打到垃圾 | 1.5.105、1.5.106 |

崩溃轮次实测散布：61 / 79 / 114 / 128 / 195 / 231 / 291 / 332 / 354 / 440 / 478 / 513 / 514 / 568 / 686 / 764 / 824 / 1094 —— 跨一个数量级，与"每轮造了多少件"和"基线内存"相关，与任何限速参数无关。

---

## 4. 根因（分层，每层都有实测）

### 4.1 成本 = 每个不同的幻化件，约 4.8–12 MB，会话内不归还

- samepiece500（500 套全是同一件）：1826 次重建、引擎自造 3676 次，private 21,073.8 → 20,359.5 MB（**净 −714 MB**），每轮增量中位数 0 ⇒ 重建次数本身不花钱。
- cycle20_500（500 套只循环 20 个不同件）：1933 次重建、4235 次自造，+964 MB **全在前 15–30 轮**（新件首次出现），之后 1900 轮平在 21.4–21.8 GB ⇒ 花钱的是"新件第一次被造"。
- 真实数据 531 套 / 2505 条 / 1973 个不同件 ⇒ 全看一遍约 9.5 GB。
- 1.5.114（引擎自造路线）：2116 件 / +10,195 MB ≈ **4.8 MB/件**；1.5.115 cellchange：换场景（含读图）后进程内存**不回落**。

### 4.2 为什么早期探针全是空的（重要教训）

引擎的时间顺序是：**worn pass 交模型记录 → 我方 attach（此时 `slot.partClone` 仍是 0）→ 引擎收尾才生成几何**。1.5.106 / 1.5.107 / 1.5.103 的探针都在"attach 前后"抓取，抓到的必然是空集（6777/6777 条 `clone 0`）。唯一抓对时机的是 1.5.100（重建**之后**抓），所以也只有它止住了崩溃。

### 4.3 引擎没有释放接口

CommonLibSSE-NG 里 `BSModelDB` 只有 `Demand()`（extern/CommonLibSSE-NG/include/RE/B/BSModelDB.h），`DBTraits::RELEASE_QUEUE_SIZE = 2` 就是崩溃时踩进去的那个队列，没有 purge/clear。1.5.113 已证明被顶掉的克隆 0 槽位、父 none、场景图够不到，却被 3–5 个插件外持有者攥着；手工 Release 到 0 等于自己制造 double free。

### 4.4 一个被自己推翻的"干净对照"

1.5.113 的 ctrl-native（SkipHide=1 + SkipAttach=1）看着"最干净"，其实双足内容与穿戴一致、`UpdateEquipment` 无事可做（8 ms/轮、−8 MB），它是**空转**，不能证明"引擎自己造几何安全"。真正的干净对照是 1.5.114（引擎自造），结果是同样涨、同样崩。

---

## 5. 上位结论：这不是本项目的移植缺陷

同一套机制在生态里已经存在十年，四代同堂：

| 代 | 仓库 | 证据 |
|---|---|---|
| 2016 LE 原版 | DavidJCobb/skyrim-outfit-system | Papyrus/OutfitSystem.cpp:92-99 `SetEquipFlag(true)` + `UpdateEquipment`；OverridePlayerSkinning.cpp:407 `CALL_MEMBER_FN(armor, ApplyArmorAddon)(race, toPass, isFemale)` |
| SE 移植 | aers/SkyrimOutfitSystemSE | 同机制 |
| 复活版（本项目 base） | metricexpansion/SkyrimOutfitSystemSE | src/cpp/hooking/Hooks_AE.cpp:19 (17792) / Hooks_PRE_AE.cpp:20 (17392) |
| 本项目 | kiriko-xx/SkyrimOutfitSystemNG | 同两 ID，单表 |

同族 mod（全部"拦 worn visitor → 决定显示集 → 让引擎造件 → SetEquipFlag + UpdateEquipment 重建整副双足"）：

- **OutfitGallery**：src/Transmog.cpp:467/477/494 `stageArmor(...)` 直调引擎 ApplyArmorAddon；:572-580 `refreshFlag` + `refreshModels`；画廊浏览每换一图 = 一次整副重建。
- **fitting-room**：src/BipedHooks.cpp:29-31 hook `24231+0x81`（ExecuteVisitorOnWorn）、:130 "MUST be called immediately after ApplyArmorAddon"（15500）；src/REAugments.cpp:769-770 `SetEquipFlag` + `UpdateEquipment`。
- **apparel-preview**：src/BipedHooks.cpp:23 `24232+0x302`、:42 `24231+0x81`、:102 `24220`；:155/181 `REL::RelocationID(24231,24725)` / `(24232,24736)`（与本项目同一批地址库 ID）；`PreviewSession::PublishAndRefresh` 使**鼠标划过一行就整副重建一次**。

**五个代码库（含上游两级）没有任何一个**做"本局造过多少个不同件"的统计或预算（全量 grep `PrivateUsage|GetProcessMemoryInfo|private bytes|budget` = 0 命中；fitting-room 只有染色贴图预算 `iDyeTextureBudgetMiB`，与几何无关）。GitHub issue 搜索：OutfitGallery / apparel-preview / DavidJCobb 的 memory、crash 关键词 0 条；fitting-room 的 #5/#6 是 TintList/面纹问题。

⇒ 缺陷是「把玩家没穿的护甲让引擎造几何」这一整类 mod 的结构性属性；他们没炸只是因为不存在"一秒几十次换装"的用法。**1.5.116 的内存预算闸门在这个生态里是第一个这类防护。**

---

## 6. 可复用的资产（重做时直接拿）

1. **1.5.116 内存预算闸门**：公式 = `min(首次判断时 private bytes + BudgetMb, 物理内存 × RamPercent)`，最低 512 MB；两处闸门 `SubstituteForModel` / `ShouldHideForModel` 都在造件前判 `MemoryBudgetSpent()`，超限 `return a_armor`（该槽露原版）；超限时走任务线程写正式存档 `SOS-Budget-YYYYMMDD-HHMMSS` 再 `RE::DebugMessageBox`（中英双语，中文用 \uXXXX UCN）；`ResetMemoryBudget()` 不因改 ini 刷新已花预算。
2. **NativeSubstitute 机制（1.5.114）**：钩子判定从 bool 改三态（原样 / 藏 / 换成哪个 ARMO），引擎在自己的 pass 里造幻化件；这是画面最干净的一条路（真甲不再隐藏后重挂，SMP/skee 都拿到引擎自己发的 ArmorAttachEvent）。
3. **探针组**：`AuditBipeds`（双足快照/共享/存活）、`HoldDisplacedClones`/`HoldReplacedClones`/`HoldAttachedClones`/`HoldRebuildClones`、`ProbeSlotOwnership*`、`ProbeHeldGeneration` + `CountSlotsHolding`（引用计数归因）、`DistinctNativePieces()`（不同件计数）、`ScopedFrameCallback` + `InFrameCallback()`、`RunOnGameThread`。
4. **离线取证工具链**：`D:\Skyrim-dev\build\dis_sos.py` / `dis_at.py`（capstone 5.0.7，`sys.path` 指向 `D:\Skyrim-dev\pylibs`）；`versionlib-1-6-1170-0.bin` 自解 ID→RVA（format 2、count 428461、delta 编码）；`D:\Skyrim-dev\build\dl6\content\SkyrimSE.exe`（MD5 817B5C2DDE00E4F14C36FAE7FAEE40A4，与崩溃日志一致）。
5. **构建/打包/守卫 SOP**：`build_1_5_N_clean.bat` + `pack_1_5_N_test.ps1`（`$ver` 变量式、打包后必须列目录确认文件名）；守卫 `tests/\*.ps1` 38 PASS / 1 FAIL（`skse_listener_replay.ps1` 缺 `bug\skse64.log`，环境性）；守卫必须 pwsh 子进程 + cwd=仓库根。
6. **实验数据包**：`build\OutfitSystemData.empty500.json`（空幻化）、`.onepiece500.json`、`.samepiece500.json`、`cycle20_500`；说明文件 `build\1.5.9x–1.5.116-test notes (zh-CN).txt`。

---

## 7. 未完成 / 后续若要重做

- **1.5.116 未实机验证**。待确认项：预算默认值是否该改成"只看内存比例"（`BudgetMb=0`）—— 当前 4096 MB ≈ 800 件，而真实数据 1973 件；超限弹窗与存档行为是否按预期（存档成功 → 弹窗 → 玩家重启）。
- **硬指标"1000 次不崩 + 幻化真生效"在当前机制下不可同时成立**：1000 次若换来 1000 个不同的件，约 5–9 GB 常驻，加上 20 GB 基线必撞顶。可交付的现实目标是"**预算内的次数不崩**"（例如 4 GB 预算 ≈ 800 件），而不是无限次。
- 若将来要真正做到"无限次"：唯一未被证伪的方向是**让引擎卸载/复用模型**（需要引擎级模型库操作，当前 CommonLib 无接口），或者**不再走整副双足重建**（1.5.111 已证明绕过引擎收尾会破坏 SMP/skee 契约，需要另起一套几何管线）。两者都超出当前实现的工作量，不建议在废弃分支上继续叠加。
- 文档滞后：`HANDOFF.md` 停在 1.5.56、`README.md` 停在 1.5.92、`VERSIONS.md` 权威到 1.5.92。本战役全程只在 `build\1.5.9x-test notes (zh-CN).txt` 里留过程记录，本文档是唯一的总结性归档。

---

## 8. 版本链（供 `git log` 对照）

```
a29a368  v1.5.92（main / 发布基线）
a6bcf6d  1.5.93  重建限速 + 共享释放守卫
775e220  1.5.94  卡死探针
c6e4143  1.5.95  重建编号 + RebuildGapMs
17e1611  1.5.96  菜单重建改走主线程任务
dbc5a5f  1.5.97  菜单窗口体标记为渲染回调，重建改到帧边界
6358bc4  1.5.98  重建后回读双足克隆
2bb11ba  1.5.99  菜单自有节奏 MenuRebuildGapMs
603d283  1.5.100 重建后永久持有双足克隆
f8c81c3  1.5.101 按窗口持有被位移克隆
8908ced  1.5.102 被顶掉克隆纳入持有
607a48c  1.5.103 attach 新建克隆也持有
7ba8ebd  1.5.104 快速选择连按 debounce
e4cf3dd  1.5.105 每次重建打印私有内存
0da612f  1.5.106 贴件前探测槽位占用
0092c2a  1.5.107 被顶掉克隆的引用计数与树归属
6cee909  1.5.108 重建结束按轮次持有
790ef06  1.5.109 重建前摘链上一世代克隆
0b2cc26  1.5.110 SkipAttach / SkipHide 二分
ccb6899  1.5.111 克隆按件缓存、切换只重挂
a6ac134  1.5.112 上一代克隆的引用计数与存活
2003ae2  1.5.113 引用计数逐项归因
0dfa9a0  1.5.114 引擎在自己的 pass 里造幻化件
ea46e8b  1.5.115 默认引擎自造 + 按不同件计成本
8d2058a  1.5.116 本局幻化内存预算 + 超限写存档/弹窗
```
