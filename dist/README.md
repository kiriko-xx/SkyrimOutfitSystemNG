# Skyrim Outfit System — NG

把任意已穿护甲的外观替换成任意套装（“幻化”），战斗数值、护甲评级、perk 与套装加成仍然读取真实护甲。

本仓库是 Skyrim Outfit System SE 0.7.0 的 **CommonLibSSE-NG 移植版**：原 C++ 幻化实现（xbyak 钩子、Papyrus 层、策略系统、ESP/脚本/翻译）全部保留，只把随包的 Rust 数据层等价改写为 C++，并在此基础上增加/替换若干功能。没有任何 fitting-room 代码。

## 1.5.93 最新说明（2026-11-29）

本版加两个设置，引擎侧的幻化逻辑一行未改（钩子安装、隐藏真甲、显示集挂载、策略、健康检查仍是 1.5.92 那套），所以 1.5.89–1.5.92 修好的行为不会回退。

- **闪退兜底**（设置 → 闪退兜底）：监视**整台电脑**的物理内存占用（含本游戏与所有其他程序），达到设定的百分比（默认 80，0 = 关闭）时，在游戏主线程写一份**正式存档**（存档名 `SOS-MemGuard-年月日-时分秒`，不是快速存档、不是自动存档），随后弹中英双语提示框请你尽快重启。两次存档至少间隔 60 秒；内存回落到阈值 −5% 以下才重新武装，所以占用停在阈值附近不会反复弹窗；读档过程中不存。
- **为什么需要兜底**：幻化每造一个新部件，引擎的模型缓存会永久占用约 5 MB（每个新部件约 12 MB 一次性成本），本插件无法释放这份缓存。所以这是兜底而不是修复 —— 越过阈值后继续大量换装仍会继续增长，看到提示请尽快重启。
- **生成幻化可以选槽位策略**（设置 → 套装生成 → 槽位策略）：以前「从 ESP 生成幻化」写死用 XXXO（只有真正穿了装备的槽位才显示幻化），现在生成时用设置里选的策略，默认仍是 XXXO；ESP 页顶部会显示当前会用的策略。已存在的幻化不会被改动。
- **调试符号**：`SKSE/Plugins/OutfitSystemNG.pdb` 与该 DLL 严格匹配，只随源码仓库提供（不在安装包里），用于分析崩溃转储。
- **产物**：`SKSE/Plugins/OutfitSystemNG.dll` = 2,332,672 字节，SHA-256 `490E42FD21B29768A954231FBB44C8D86DD183DD81E1997F60B564018DA598C8`，FileVersion 1.5.93.0。

## 1.5.92 说明（历史，被 1.5.93 取代）

本版只动界面与语言，引擎侧（钩子安装、隐藏真甲、显示集挂载、策略、健康检查）一行未改，所以 1.5.89–1.5.91 修好的「幻化不生效 / 缺件 / 光头 / 启动崩溃」不会回退。

- **「自动」语言改为跟随菜单语言**：语言选「自动（跟随菜单语言）」时，读 `Data\SKSE\Plugins\SKSEMenuFramework.ini` 的 `[Fonts]` 段 —— `EnableChinese` / `EnableJapanese` / `EnableKorean` / `EnableCyrillic` / `EnableThai` / `EnableTurkish` / `EnablePolish` / `EnableVietnamese`，取第一个打开的（顺序同上），一个都没开就是英文。以前读的是游戏的 `sLanguage`，而框架的字体开关与那个设置无关，容易把中文压回英文。
- **中文文本来自 DLL 内置词典，不依赖翻译 txt**：`interface\translations\` 下那两份是可选的外部覆盖层（给译者、手改措辞用）。不替换它们，中文照样完整显示；只有你改过 txt、或要加别的语言时才需要覆盖。
- **从 ESP 添加单个部件：槽位冲突点名占位件**：点到一件与当前预设槽位重叠的护甲时，提示直接写清哪个槽位、被哪几件占着，例如「「新件」（槽位 32）要用的槽位已被本预设占用：「旧件」（槽位 32）。」；点「替换冲突部件」换成新件，点「取消」保持原样。提示与按钮就画在被点的那一行下面，不再跑到顶部去。
- **幻化页打开时自动停在当前穿着的预设**：进「幻化」页时列表自动选中并滚动到角色当前穿的那套（若它被搜索框过滤掉则不动列表）。以前每次都从第一页第一行开始。
- **产物**：`SKSE/Plugins/OutfitSystemNG.dll` = 2,322,944 字节，SHA-256 `499B1ABA86E8F84B3DBF5F487BA87021DC1D72EFC4BCFE3D08E1A6382A12A0F2`，FileVersion 1.5.92.0。
## 1.5.81 说明（历史，被 1.5.92 取代）

本版是 1.5.65 之后的第一个正式发布，把 1.5.66–1.5.81 这条测试包线一次性收尾。三块内容：热键录制重做、快速选择窗口的收尾细节、钩子与别的插件共存。

- **热键录制（两个窗口：随机套装热键、快速选择热键）**
  - 组合键按「同时按住的键是否还是那一组」判定：全部松开才确认；松开一个再按一个是「不是同时按下」的提示，不会把先按下的修饰键当成结果（以前录 `Alt+O`，只按 Alt 就会触发）。
  - 录制窗口打开期间，键盘与手柄的输入由本插件独占：Esc 只取消这次录制、不再关掉 SKSE Menu Framework 的主菜单；手柄 B（返回）、LB、LT/RT 都不会漏给宿主菜单，扳机也能录进组合键。
  - 手柄按键与扳机按 XInput 的真实布局读取，LT/RT 有行程阈值，按住即显示；手柄组合键按按下的先后顺序显示。
  - 「Change Outfit」能力键与快速选择键在两个设备上行为一致：只有当「Change Outfit」这个能力**当前被选中**时按键才归本插件，否则原样交给游戏（不会抢走别的能力的键）。
- **快速选择窗口**：Esc 与 Tab 都能关闭（搜索框有焦点时也可以）；底部键位提示按键盘 / 手柄分成两行，窗口窄时自动折行，不会把提示截断。
- **日志**：不再额外生成只有一行版本号的 `SkyrimOutfitSystemNG.log`（框架自带的默认 logger 已关）。日志仍在 `Documents\My Games\Skyrim Special Edition\SKSE\OutfitSystemNG.log`。
- **与别的插件共存**：
  - 别的插件抢先钩住幻化显示要用的函数时（真实案例：InventoryLagFix.dll 先把 `InventoryChanges::ExecuteVisitorOnWorn` 换成了跳转），本插件顺着跳转链跟到真正的落点再钩，两边都保留。
  - 落点离本插件的跳板超过 2 GB 时，自动在站点旁边分配一个远跳桩把分支接过去，不再因此把幻化整局关掉。
  - 5 字节分支由插件自己写（`E9 rel32`），不再经 CommonLib 的跳板槽；AE 上启动即弹 `displacement is out of range` 并退出游戏的问题已修。
  - 每条分支写完都读回校验，并在 data loaded 与 post load game 各复查一次；站点被别的插件覆盖时，日志会点名是哪个插件接管的这一处，不会静默失效。
  - 幻化确实装不上时不再静默降级：会弹一个提示框说明「本次会话幻化不可用」，具体原因在同一次会话的日志里。
- **版本支持**：SE 1.5.97 与 AE 1.6.1170 均已实机确认；其余 AE 版本只做静态审计（Address Library 覆盖 + 双 exe 反汇编对表），未逐版本实机。
- **产物**：`SKSE/Plugins/OutfitSystemNG.dll` = 2,301,440 字节，SHA-256 `4D443994587528CF48FC19524E6A85F9E507EDDED8F87385D8E21081BF553121`，FileVersion 1.5.81.0。
## 1.5.56 说明（历史，被 1.5.81 取代）

本版把 1.5.47–1.5.55 的开发线一次性收尾发布（1.5.54 / 1.5.55 只出过测试包）。

- **Z 键即时打开快速选择**：以前按 Z 要等「Change Outfit」这个能力的施法动画放完，窗口才出来，手感像有冷却。现在按 Z **当帧**就弹出快速选择窗口，同一个键 0.5 秒内只开一次。配置在 `Data\SKSE\Plugins\SkyrimOutfitSystemNG.ini` 的 `[RandomOutfit]` 段：
  `QuickPickerKey = Z`（留空即关闭；`QuickSlotRandom = on` 时按键不做任何事，随机换装仍由能力本身负责，避免抽两次）；暂停类菜单（背包 / 地图 / 控制台）打开时不会触发。按键本身不拦截事件，能力照常施法，只是它的开窗请求发现窗口已开就忽略，不会开两次。
- **日志瘦身**：没开 `[Debug] ExtraLogging` 时，日志里每张 ESP 只剩一行摘要，例如 `ESP outfits: preview [[SSE] Personal Pack vol.2.esp] candidates=30 pending=0 filtered=0 capped=false reason=-`；以前那种逐件 `input [...]`、逐预设 `candidate [...]` 的刷屏只在开了 `ExtraLogging` 才出现。摘要行现在还带「待判断原因」计数，一眼能看出为什么有件没进预设。
- **中文界面不再夹英文**：内置词典扩到 341 条，并重写了随包的 `Data\interface\translations\SkyrimOutfitSystemNG_english.txt` / `_chinese.txt`（各 341 行）。批量删除工具栏、ESP 预览、编辑器里的「从 ESP 添加单个部件」、设置页的提示全部有译文；这两份 txt 也可以直接改（编码 UTF-16LE，分隔符是 TAB），改完在设置里点 `Reload the language files` 生效。
- **从 ESP 自动生成幻化（1.5.54 定稿，用户已验收）**：同一标签（例如 `[URGF]`）的一整套件会整装生成，不再被拆成一件一个预设；只占一个槽位的款式（发型 / 鞋 / 眼镜包）不再受 32 个变体上限约束；预设总数满 96 时改为收录到满，其余逐件在列表里写明原因，不再整族丢弃。按住不放的待判断件现在会显示「同一槽位已有别的件，这件未采用」之类的原因。
- **批量删除（1.5.55）**：幻化列表搜索行右侧勾上「批量删除」，每行前出现勾选框，工具栏实时显示「已勾选 N 套幻化」，支持本页全选 / 本页取消 / 全部筛选结果 / 清空勾选，删除时同步清掉角色与状态上的指派。
- **从 ESP 添加单个部件（1.5.55）**：套装修辑器「添加护甲」区新增折叠项，选插件 → 列该 ESP 的全部槽位护甲 → 点一件加入；已在身上的件标 `[槽位已占用]`，可勾「只显示槽位空闲的」。
- **一槽一件（1.5.55 起全路径强制）**：不管用预设创建、替换整套、Papyrus 接口、剪贴板粘贴、编辑器添加还是 ESP 预览，同一个身体槽位只会留第一件，被挤掉的件写进日志：`Slot rule: [...] preset='...' dropped XXXXXXXX '...'`。FX 位（槽位 61）不算身体槽，不会再被误判撞槽。
- **产物**：`OutfitSystemNG.dll` 2,207,232 字节 / `42dcf428…` / FileVersion `1.5.56.0`；完整包 31 个条目，解包后每个文件的 sha256 见 `SHA256SUMS.txt`。
## 1.5.45 说明（历史：金件「按 ESP 添加单件」的起点，分组仍是启发式）

- **金件「按 ESP 添加单件」**：原来的「按 FormID 添加单件」要自己手输 `000800` 这种本地 FormID，实际没法用，已整体删掉。现在点 `按 ESP 添加单件...` → 选一个 ESP → 页面下方列出该 ESP 的全部槽位护甲（带搜索框、`[已加入]` 标记、`[槽位 30/32/…]`）→ 点一件就加进去。选中左侧金件组后，右侧编辑器底部也是同一个列表（只含该组所属 ESP 的装备）。
- **从 ESP 生成套装按服装名分组**：同一个 ESP 里有多套服装时，按「名字前几个词的最长共享前缀（至少两件共享、最多 4 个词）」分成几组服装，各组再按槽位冲突拆变体。只有一套衣服的 ESP 生成的名字与以前完全一样（`<ESP名称>` / `<ESP名称>_1`），多套时是 `<ESP名称> <服装名>`。日志 `ESP outfits: … in K name group(s); …` 里的 K 就是分出来的套数。
- **金件仍然只有「导出」才写盘**（`[not saved] …` 提示不变）；生成套装仍是「需要已装备才显示幻化」（`XXXO`），可按设置里的开关自动收藏。
- **引擎侧一行未改**：注入壳 / 贴件语义 / 槽位清理 / `.tri` 推导 / 场景套装 / 钩子安装都没动，1.5.25 / 1.5.34 / 1.5.42 / 1.5.44 已修的东西不受影响。
- **未实机验证**：分组口径是启发式，两种已知偏差（两套前缀恰好相同会被并成一组；同一套里某件第一个词不同会掉进「其余」组）只影响命名与分桶。
## 1.5.44 最新说明（历史，金件仍要求手输 FormID、套装不按服装名分组）

- **修：金件列表依旧点不中**（m10689）—— 1.5.43 给行补了显式宽高，但没修控件 id：`Golden::Groups()` 每帧返回一份新副本，组行却用 `IG::PushID(group.plugin.c_str())` 把**指针**压进 id 栈（`const char*` 命中 `PushID(const void*)`），指针每帧都变 ⇒ ImGui 认为「按下」与「松开」不是同一个控件 ⇒ 点击被丢弃。旁证：同一页的插件选择器用 `PushID(it->order)`（整数）所以能点；「添加某个 ESP 的全部装备」是代码直接赋值，所以那一组会「自动焦点中」。
- **修法**：组行改用行号做 id（`IG::PushID(static_cast<int>(rowIndex))`，`Golden::Groups()` 按插件名排序，行号跨帧稳定）；选中日志从 `debug` 提升到 `info` 并带位置：`Menu: golden group <名字> selected (<第几行> of <总数>).` —— 默认日志级别就能看出点击有没有进到代码里。
- **没动的东西**：1.5.43 的三条修复（显式命中矩形、两栏宽度夹紧、只有「导出」才写盘 + `[not saved]` 提示、light 插件 id 宽度）原样保留；引擎侧（钩子 / 贴件 / 槽清理 / `.tri` / 场景套装）一行未改。
- **产物**：`OutfitSystemNG.dll` 2,042,368 字节 / `859d81d5…` / `1.5.44.0`；测试包 `SkyrimOutfitSystemNG-1.5.44-test.zip` 只含 DLL + 说明，可直接用 MO2 装。
- **未实机验证**：判据只有日志里那行 `Menu: golden group … selected (N of M).`（有 = 点击通了；没有 = 仍被吃掉）。

## 1.5.43 说明（历史，其金件列表仍点不中：组行把字符串指针当 ImGui id）

- **修：金件页三处**（m10387）—— ①左侧金件列表「鼠标很难点中，或者说压根点不中」；②取消金件 JSON 的自动导出，改成界面上提示、点「导出」才写盘；③「添加某个 ESP 的全部装备」之后，右侧单件菜单每行都显示 `<当前加载顺序里没有>`。1.5.42 的删除崩溃已被用户实机确认修好。
- **点不中的原因**：组行用的是 `IG::Selectable(label, isSelected)`（尺寸默认 `(0, 0)`），命中矩形只有一行文字高；再加上左栏宽度取用户可拖的 `outfitListWidth`、右侧编辑栏 `BeginChild(..., ImVec2(0, 440))` 的 0 表示「剩余宽度」，剩余宽度为负时右栏会盖到左栏上把点击吃掉。
- **自动写盘的原因**：1.5.39 起「批量添加 / 移除单件 / 移除整组 / 手输添加」四处都在改完立刻 `Golden::SaveToDisk()`，用户没有「先改完再保存」的余地。
- **`<当前加载顺序里没有>` 的原因**：金件存的是 `formId & 0x00FFFFFF`，对 light(ESL) 插件这 24 位里高 12 位是**运行时的光索引**（日志里 `002E280C` / `002E1D66` / `002E0823` 的高位 0x2E0/0x2E1/0x2E2 连续递增就是证据），而 CL-NG 的 `TESDataHandler::GetFormID` 对 light 插件返回 `0xFE000000 + (lightIndex << 12) + formID`（不掩码）⇒ `LookupForm` 把光索引叠两次 ⇒ 一条都查不到（`Golden items: 0 entr(ies) resolved, 61 missing.`）。
- **修法**：①`PluginScan` 记住每个插件是不是 light 文件，新增 `LocalIdFor()`（light 掩 `0xFFF`、其它掩 `0xFFFFFF`）与 `ResolveForm()`（掩码 id 优先、24 位兜底），金件的增 / 批量增 / 解析 / 加载归一化与菜单单件行全部改走它们 —— **你现存那 61 条旧档在加载时自动修正**，下一次导出写成干净 id；②新增 `GoldenRow()` 给组行与插件选择器显式宽高，左栏自动收窄到 `[240, 可用宽-320]`、右栏最小 320，两栏不再重叠；③新增 `g_goldenDirty`，四处自动保存改成置脏，`RenderGolden()` 里只有「导出」按钮会写盘，数据路径下面常显 `[not saved] The changes live in memory only; press Export…` / `Changes reach the file only when you press Export.`（改动仍在内存里立即生效，只是不落盘）。
- **未改动**：引擎侧（注入壳 / 贴件语义 / 槽位清理 / `.tri` 推导 / 场景套装切换 / 钩子安装）、逐槽策略、从 ESP 生成套装、金件存库锁一律未动。
- **未验证**：本机没有游戏。点不中的根因是按 ImGui 语义 + `MenuUI.cpp:737-738` 那处「显式给宽高才点得中」的既有写法推断，light id 宽度是从日志 id 分布加 `GetFormID` 不掩码的事实推出。实机请按 docs/TESTING.md §3.51 走，重点看 `Menu: golden group <名字> selected.`、`[not saved] …` 与 `Golden items: N entr(ies) resolved, 0 missing.` 三条日志。

## 1.5.42 说明（历史，删除崩溃已由 1.5.43 修；其金件页仍每次点击自动写盘）

- **修：删除幻化套装预设时闪退**（m10183）。1.5.41 的启动闪退已经好了；同一版在新问题上崩：菜单里把套装列表翻到第 2 页及以后、删掉一套预设就闪退（第 1 页删除不触发）。
- **原因**：删除按钮先把套装删掉、把过滤列表清空（`g_filtered.clear();`），紧接着仍按**删除前**的页码算本页区间 —— `end` 变成 0 而 `begin` 还大于 0，`end - begin` 是无符号减法，下溢成接近 `SIZE_MAX`，`pageFavorites.assign(...)` / `pageArmorCounts.assign(...)` 抛 `std::length_error("vector too long")`，异常从菜单渲染回调逃出直接终止游戏。
- **修法**：先取当前总数 `total`，把 `begin` / `end` 都夹进 `total`（`begin <= end <= total` 恒成立），再算区间；另加 `tests/menu_page_slice.ps1` 把这条夹紧锁住，防止以后被改回去。
- **未改动**：引擎侧（注入壳 / 贴件语义 / 槽位清理 / `.tri` 推导 / 场景套装切换 / 钩子安装）与金件存库（1.5.41 的递归锁 + 两处兜底）一行未改；1.5.25 实测正常的基础幻化、1.5.34 已验收的场景切换都不受影响。
- **未验证**：本机没有游戏，崩溃点由自写 PE 解析把栈帧对位到 `MenuUI.cpp` 的 `RenderOutfits` 并复核 `size_t` 下溢路径得出，不是实机复现。删除后应看到 `Outfits: deleted '<名字>': yes.` 且页面继续正常渲染。
## 1.5.41 最新说明（2026-11-21，历史，启动闪退已由 1.5.42 修）

修 1.5.40 的**启动即闪退**（m10014），**引擎侧与菜单功能一行未改**。

- **崩溃原因**：金件库的锁是普通 `std::mutex`，而导入路径持锁后又调用了会再次加锁的 `TotalCount()` —— 同线程二次加锁时 MSVC 不是死等，而是抛 `std::system_error("resource deadlock would occur")`；这个异常在 SKSE 的消息回调里没人接，直接关掉游戏。1.5.39 那次金件页崩溃前已经把 `Data/SKSE/Plugins/OutfitSystemGoldenItems.json` 写出来了，所以从 1.5.40 起只要启动就崩。
- **修法**：①锁改 `std::recursive_mutex`；②持锁代码改用不自锁的 `TotalCountLocked()`；③`kDataLoaded` 的金件加载整体包 `try/catch` —— 读失败只打 critical `Golden items: the store could not be loaded (…); the golden list stays empty for this session.`，游戏照常进；④消息回调拆成 `HandleMessage` + try/catch 壳，异常只打 `Message handler: an exception escaped (…); …`，绝不再逃出 SKSE。
- **没动什么**：注入壳、贴件语义、槽位清理、`.tri` 推导、场景套装切换、钩子安装、逐槽策略 / ESP 生成 / 金件功能、JSON 格式、Papyrus 函数全部原样。1.5.25 实测正常的基础幻化、1.5.34 已验收的场景切换、1.5.40 的两处修复都不受影响。
- **未实机验证**：本机无游戏，判据是崩溃栈字符串（`resource deadlock would occur`）+ 自写 PE 解析的帧对位（`MessageHandler` → `Golden::LoadFromDisk` → `Golden::ImportText`）+ 源码核对。
- **装完看这三行**：`Golden items: N entr(ies) loaded from …`（正常）、`Golden items: the store could not be loaded …`（兜底，把该行发回）、`Message handler: an exception escaped …`（应为 0 条）。

## 1.5.40 说明（历史，启动闪退已由 1.5.41 修）

修 1.5.39 实机报出的两处菜单回归（m09740），**引擎侧一行未改**（钩子安装、贴件语义、槽位清理、`.tri` 推导、`SceneOutfits` 全部零改动）。

- **ESP 列表不再为空**：「从 ESP 生成套装」点「Choose a plugin...」后，列表按 `entry.armors == 0` 过滤（该 ESP 只要有覆盖槽位的护甲就列出来）。旧版用服装计数 `outfitArmors` 过滤，而服装判据只查男性模型 —— 只做女性服装的包男性模型为空、全库被判「非服装」，列表就被清空了。现在判据同时看 `RE::SEXES::kMale` 与 `kFemale` 的 `bipedModels[sex]` / `bipedModel1stPersons[sex]`，名字判据放宽为 `GetFormEditorID()` 或 `GetFullName()` 任一非空。
- **金件页不再闪退**：旧版把 `I18n::T()` 的返回值直接当 printf 格式串，而中文译文把占位符换了顺序（`"%zu piece(s) of %s added."` ↔ `"已添加 %s 的 %zu 件。"`），`%s` 位置拿到 `std::size_t` 当指针 ⇒ `EXCEPTION_ACCESS_VIOLATION at OutfitSystemNG.dll+0125E41`（读 `0x8`）。两处中文串已改为与英文同序。
- **新增翻译护栏**：`I18n::Apply()` 现在逐条校验译文与英文的占位符序列（`PlaceholdersMatch`），不一致就忽略该条并回退英文，同时 warn `Language: '<译文>' does not use the placeholders of '<英文>' in the same order; …`。以后手改 `SkyrimOutfitSystemNG_zh.txt` 写错占位符也不会把游戏打崩。
- **新增统计日志**：`PluginScan: N of M slot armour record(s) count as clothing (U unnamed, F FX only, A without an addon, X without a model); P plugin(s) carry slot armour.` —— 若 `X` 偏大说明服装判据仍不覆盖你环境里的某类件，把这行发回。
- **未验证**：本机没有游戏。静态侧 `BUILD_EXIT=0`（0 error / 0 warning）+ 守卫测试 15 项 PASS（新增 `tests/golden_menu_guards.ps1`）；DLL `OutfitSystemNG.dll` 2,036,224 字节 / `95c2b38848bf3d3f2a0577f2b611b8cbc06c7ad76f653674eb89fbcb5a5618bf` / `1.5.40.0`。测试包 `SkyrimOutfitSystemNG-1.5.40-test.zip` 只含 DLL，可直接用 MO2 装上替换。
## 1.5.39 最新说明（2026-11-20，两处回归已由 1.5.40 修）

菜单层三项新功能，**引擎侧一行未改**（钩子安装、贴件语义、槽位清理、`.tri` 推导、`SceneOutfits` 全部零改动，`git diff v1.5.34 HEAD -- src/cpp/hooking src/cpp/MorphRefresh.cpp src/cpp/SceneOutfits.cpp` 为空）。

- **逐槽策略编辑器只对被选中的套装展开**（m09191②）：旧实现是一个全局布尔，勾一次就让所有套装的策略面板一起展开；现在展开状态按套装名保存在 `MenuOutfitEditor.cpp` 的 `std::unordered_set<std::string> g_slotPolicyOpen` 里。JSON 仍是每套自己的 `slotPolicy` / `slotPolicies`，导入导出格式不变。
- **新增「从 ESP 生成套装」**（m09191③）：幻化页底部「Choose a plugin...」列出按加载顺序倒序排列的 ESP，选中后扫描该 ESP 的护甲生成套装，默认名 = ESP 名称；同槽位多件拆成 `ESP名称_1`、`ESP名称_2` …；槽位策略统一「需要已装备（槽位有装备时才显示幻化）」；生成后左侧列表焦点跳到第一套生成的套装；变体上限 32。设置页与生成块里都有「生成的套装自动收藏」开关（`[Customization] EspOutfitAutoFavorite`，默认打开）。
- **扫描只收正常服装**（m09426）：`PluginScan::IsOutfitArmor()` 要求 ①有 EditorID、②至少覆盖一个非 FX 槽位（FX = 掩码第 31 位 / CK 槽 61）、③至少一个 armor addon 有模型；分桶时 `mask & ~kFxBit`，FX 位不进任何槽。被排除的记录数量会显示在 ESP 列表与生成结果里。
- **新增「金件」页**（m09191④）：数据存 `Data\SKSE\Plugins\OutfitSystemGoldenItems.json`（与幻化 JSON 分开），左侧按 ESP 分组、右侧增删单件，支持「添加某个 ESP 的全部装备」与「按 FormID 添加单件」（`000800` 或 `Plugin.esp:000800`，必须真实存在）。**金件不筛选**：FX 特效、没有 EditorID 的件都能加（m09426）。旧 `SkyrimOutfitSystemNG.ini` 的 `goldenItems` 首次加载时迁移一次。
- **未验证**：本机没有游戏。静态侧 `BUILD_EXIT=0`（0 error / 0 warning，DLL `OutfitSystemNG.dll` 2,030,592 B / `1.5.39.0`）+ 守卫测试 `tests/esp_outfits_filter.ps1` 等 7 项通过；菜单交互与生成结果**全部未实机验证**。详见 `docs/DELIVERY.md` §4.63 与 `docs/TESTING.md` §3.47。

## 1.5.34 最新说明（2026-11-18，历史）

修「OStim 场景开始后幻化压根没切换」（m07842）。1.5.33 把「按地点/状态切换」的线程门禁 `OnGameThread()` 一起抄进了场景模块，而 OStim / SexLab 的事件来自它们自己的工作线程 → 事件在查名字之前就被丢掉。

- **改了**：`SceneOutfits.cpp` 里离线程事件改走一次 `SKSE::GetTaskInterface()->AddTask([eventName]{ Dispatch(eventName); })` 交接到游戏线程；新增单一入口 `void Dispatch(const std::string&)`；游戏线程上的事件仍内联执行。不建队列、不加 `Tick()`。
- **没改**：换装调用序列仍是 `setOutfitByName()` + `refreshArmorFor()`（与按地点/状态切换同两步）；钩子层、注入壳、贴件语义、槽清理、`.tri` 推导、DLL 文件名（`OutfitSystemNG.dll`）零改动。
- **未验证**：尚未实机验证。若日志出现 `scene started; 'A' -> 'A_sex'.` 而模型仍不出现，那是「切了但 3D 不刷新」的另一层问题。
## 1.5.33 最新说明（2026-11-18，历史，其 `OnGameThread()` 门禁把工作线程场景事件整条丢弃）

**验证状态（1.5.33）**：尚未实机验证。Release 全量重编 `BUILD_EXIT=0`，0 error / 0 warning；DLL `OutfitSystemNG.dll` 1,934,848 B，FileVersion `1.5.33.0`，SHA256 `8c23e5ee…`（`build/Release` 与 `dist` 一致）。

- **按你的要求回退到 1.5.29 再改**（m07666）：源码基线 `git checkout v1.5.29 -- src`，撤掉 1.5.30 的「补跑装备 pass」、1.5.31 的「重建 3D 模型」、1.5.32 的场景入口写法，只留「场景套装」这一件事。
- **改的是 SexLab / OStim 的 `_sex` 模块，不是「按地点/状态自动切换」**：`AutoSwitch.cpp` / `AutoSwitch.h` 从 1.5.29 到本版**一行未改**（`git diff v1.5.29 HEAD -- src/cpp/AutoSwitch.*` 为空）；`_sex` 换装一直在 `SceneOutfits.cpp`。
- **换装方法照抄「按地点/状态自动切换」**：新增 `OutfitSystem::setOutfitByName()`，与 `setOutfitUsingState()` 并排；场景开始/结束都走同两步 —— 锁内指派名字、锁外 `OutfitSystem::refreshArmorFor()`，与 `AutoSwitch::Evaluate()` 完全同构。
- **场景专用机件全部删除**：SKSE 任务队列（`QueueSceneEvent` / `DrainSceneEvents` / `ScheduleDrain`）、`Tick()` 心跳及 `main.cpp` / `NGHotkeys.cpp` 两处调用都不在了；事件在 `ModCallbackEvent` sink 里同步执行。开始/结束日志升到 info（`SceneOutfits: OStim scene started; 'A' -> 'A_sex'.` / `SceneOutfits: OStim scene ended; 'A' restored.`），不用开 Verbose 就能判定。
- **未改动**：幻化钩子、注入壳、贴件语义、槽清理、`.tri` 目标推导、DLL 文件名 `OutfitSystemNG.dll`；1.5.25 已实测确认的基础幻化与空幻化不受影响。
- **未实机验证**：1.5.29–1.5.32 的日志都显示场景开始时装备 pass 其实跑过（`Armor Refresh for …` + `Custom: attaching 5 outfit-only piece(s) …`）。若本版模型仍不出现，说明差异不在这两步调用，需要按新日志另找方向，届时请把 `SceneOutfits:` 前后 20 行一起发回。

## 1.5.32 最新说明（2026-11-18，历史，其场景入口写法被 1.5.33 取代）

**验证状态（1.5.32）**：尚未实机验证。Release 重编 `BUILD_EXIT=0`，0 error / 0 warning；DLL `OutfitSystemNG.dll` 1,937,920 B，FileVersion `1.5.32.0`，SHA256 `da9ec899…`（`build/Release` 与 `dist` 一致）。

- **按用户要求删掉「_sex 套装专属逻辑」**（m07382 / m07424）：场景套装现在**只做两件事** —— 找对名字、切套装。1.5.30 的「补跑几次装备 pass」与 1.5.31 的「重建 3D 模型」全部删除：用户实机证明两者都无效（`attaching …` 每次都执行、`Model Rebuild for` 也跑了，模型仍不出现）。
- **切换走的就是「点套装列表」那条函数**：`SceneOutfits` 的开始/结束一律调 `Features::AssignOutfit()`，与菜单里点 Wear、快速选择窗口按 E 完全同一条路；参考了按地点/战斗切换的实现方式，场景事件在**游戏线程上同步**执行（不再排进 SKSE 任务队列）。
- **名字查找更宽容**：先试 `<当前套装>_sex`，找不到就在全部套装名里做**忽略大小写**匹配；仍没有就打一行 info 提示建一套同名套装，幻化保持不变。`_sex` 套装里的槽位规则完全由你自己在套装编辑器里配置，代码不再有任何特判。
- **未改动**：幻化钩子、注入壳、贴件语义、槽清理、`.tri` 目标推导、DLL 文件名 `OutfitSystemNG.dll`；1.5.25 已实测确认的基础幻化与空幻化不受影响。
- **未实机验证**：场景里身体/手/脚槽若仍为空，问题不在切换路径（1.5.31 日志里的 `HairTintDiagnostics` dump 显示这些槽其实有几何），需要另找方向；届时请连同日志与 3P/1P 段一起发回。

## 1.5.31 最新说明（2026-11-18，历史，其修法已被用户否决）

**验证状态（1.5.31）**：尚未实机验证。Release 重编 `BUILD_EXIT=0`，0 error / 0 warning；DLL `OutfitSystemNG.dll` 1,941,504 B，FileVersion `1.5.31.0`，SHA256 `c8c8ae5d…`（`build/Release` 与 `dist` 一致）。

- **修「场景开始/结束都必须按一次 Tab/Z 才显示」（m07050）**：1.5.30 的三次自动补跑 in 场景切换时确实全部执行、每次都有 `Custom: attaching N outfit-only piece(s)`，但模型仍不出现 —— 同帧诊断 dump 显示 biped 槽里**已经有几何**。结论：装备通道（biped 条目）→ 几何物化 → **上屏（引擎重建 3D 模型）** 是三层，缺的是第三层；开/关一次菜单之所以灵，就是因为它让引擎重建了模型。
- **新增 `OutfitSystem::rebuildActorModel()`**：`Actor::Update3DModel()` + `Is3DLoaded()` 守卫，在 `MorphRefresh` 随访链第 2 步（120 / 400 / 900 ms 中的 400 ms 那次）之前调用一次，日志 `Model Rebuild for …` / `asking the game to rebuild the model of … (follow-up 2 of 3)`。
- **场景入口照用户要求改写**：`SceneOutfits` 删掉自己拼的 `set_outfit_c` + `RefreshActor`，场景开始/结束直接调 `Features::AssignOutfit()` —— 与「点套装列表」完全同一条函数；失败时打 warn 并保持原幻化。
- **未改动**：幻化钩子、注入壳、贴件语义、槽清理、`.tri` 目标推导、DLL 文件名 `OutfitSystemNG.dll` 全部保持 1.5.30 状态；1.5.25 已实测确认的基础幻化与空幻化不受影响。
- **未实机验证项**：`Update3DModel()` 是否足够让引擎采用刚写入的克隆（依据是菜单开合时引擎自己做的正是这件事）；若重建后仍不显示，需要按新日志再定位缓存层。

## 1.5.30 说明（历史，已被 1.5.31 取代）
**验证状态（1.5.30）**：尚未实机验证。Release 重编 `BUILD_EXIT=0`，0 error / 0 warning；DLL 1,939,456 B，FileVersion `1.5.30.0`，SHA256 `2d0d968953abe0c3715cf1e2e8b882b2d410d937fc30e0a8659dda451d79cfda`，`build/Release` 与 `dist` 一致。

- **模块改名（重要）**：从 1.5.30 起插件文件名是 **`OutfitSystemNG.dll`**。安装前请删除旧的 `Data/SKSE/Plugins/SkyrimOutfitSystemNG.dll`，两个名字同时存在会双加载。插件内部身份不变：日志仍写 `SkyrimOutfitSystemNG.log`，Papyrus 名、翻译文件前缀、存档标识都不变，存档可继续用。
- **修「场景里切 `_sex` 不显示、必须按一次 Tab/Z 才更新」（m06712）**：真因不是调度器坏了，而是「幻化集已切换」不等于「渲染模型已更新」——一次装备 pass 只把 `addon`/`part` 写进 biped 槽，真正被渲染的克隆几何要由后续 pass 物化。快速换装窗之所以「一按就出来」，是因为开关菜单让引擎自己连跑十几轮 pass；脚本路径（场景开始/结束）一次 pass 之后没有任何后续 pass。现在每次切换后由 `MorphRefresh::RequestOutfitPasses()` 补跑 120 / 400 / 900 ms 三次装备 pass，日志会看到 `MorphRefresh: repeating the equip pass for <FormID> (follow-up N of 3), because one pass alone does not materialise the illusion.`
- **统一入口**：`Features::RefreshActor()` 末尾调用上面的补跑；`SceneOutfits` 的两处场景切换改为走 `Features::RefreshActor(player)`，与「点套装列表」共用同一条序列。新增的切换入口也必须走它。
- **未改动**：幻化钩子（`Hooks.cpp` 注入壳、站点选择）、贴件语义、槽清理策略、`.tri` 目标附加逻辑全部保持 1.5.29 状态；1.5.25 已实测确认的基础幻化与空幻化不受影响。
- **未实机验证项**：三次 follow-up 是否能覆盖所有套装的物化时机；某件装备若 900 ms 后仍未物化，可再加一档延迟（结构无需改动）。

## 1.5.28 说明（历史）

**验证状态（1.5.28）**：尚未实机验证，不能声称已实机修好。生产函数路径回归 6/6 通过；最终 Release BUILD_EXIT=0，DLL 版本/哈希与交付副本一致。包内逐文件清单见 SHA256SUMS.txt；最终 zip 大小、哈希及解包复核记录见包外 VERSIONS.md 与同名 .zip.sha256，避免自引用。

- **修正资源路径**：1.5.27 日志里的模型路径已经带 `meshes` 前缀，`TriFileExists()` 又加一次，实际探测成 `meshes\meshes\...`；1.5.28 规范化模型/TRI 路径，资源打开路径只保留一次 `meshes` 前缀。
- **收紧 BODYTRI 诊断**：不再只按 extra data 名称匹配；必须是 `NiStringExtraData`、路径非空且对应资源可打开才计数。日志改为 `has readable BODYTRI resources on N of M...`，并明确 `paths only, not proof of TRI shape matching or morph movement`。N/M 只是路径资源可读性，不是 TRI shape 名匹配、顶点移动或实时跟随的成功证据；即使 N=M 也不能宣告修好。
- **分离模型缓存**：以实际 addon（ARMA）+ sex + 1P/3P 区分缓存；1P 选择 `bipedModel1stPersons`，3P 使用第三人称模型，避免多 ARMA、性别与视角之间串用路径。
- **保留有效回调**：去掉会误吞所有 biped 回调的 `IsIllusionClone` 过滤，只用 `selfWrite` 防止自家写入重入。provider 调用前采集几何签名，再作调用后比较，避免把已更新的状态当基线。
- **自动刷新不摘幻化**：自动 morph 刷新不再 `CycleIllusion` 摘掉再穿回，而排队 `RequestBake`；不改基础幻化钩子、不清身体槽，也不以重新穿脱作为自动兜底。
- **共享 extra data 安全性**：规范化已有 BODYTRI 时，不原位改写共享字符串；为该节点创建新的 `NiStringExtraData` 替换，持有 `NiPointer` 保留原对象，替换失败时恢复。`GetBodyMorphs` 等未使用虚槽的声明签名纠正，虚表槽顺序不变。
- **能力边界**：主机制仍依赖 RaceMenu 自己的 morph 遍历能访问克隆件、TRI shape 能匹配。拿到且通过版本门禁的接口时才可额外重放；无接口重放不能保证实时，轮询/路径可读日志都不能替代实机顶点与外观验证。

### RaceMenu 接口拿不到时

SKSE64 2.0.20 的 `RegisterListener(nullptr)` 只订阅注册当时已有的 sender 列表（含当时预留槽），不是对未来 sender 的持续订阅；skee 的 `[Features] bEnableEarlyRegistration=1` 若使其过早注册，可能漏掉后加载的 SOS。`QueueProviderRetry()` 只重发消息，不能补建 skee 对 SOS 的订阅关系。公开配置修法：检查**实际游戏生效的** `Data/SKSE/Plugins/skee64.ini`，若 `[Features] bEnableEarlyRegistration=1`，由用户改为 `0` 并完全退出、重启游戏；不自动修改，也不打包用户 ini。当前没有本次 `skse64.log`，不能断言本次配置必为 `1`。协议依据：[SKSE v2.0.20 PluginManager.cpp L488–616](https://github.com/ianpatt/skse64/blob/v2.0.20/skse64/PluginManager.cpp#L488-L616)。

> **1.5.28 纠正（历史说明，不作当前验收依据）**：旧文档将握手归因于“仅消息嵌套”/receiver 名字错位的解释已纠正，实际是注册时机导致 sender 订阅遗漏；主线程 Queue 重试并非完整修法。旧 `carries a .tri morph target on N of M`、`N > 0` 或 `N = M` 判定均不充分，不能证明 TRI shape 匹配或 morph 顶点移动；旧实时成功措辞是当时目标/假设而非实机结论。当前以 1.5.28 最新章节为准。

## 支持版本

| 运行时 | 状态 |
| --- | --- |
| Skyrim SE 1.5.97 + SKSE64 2.0.20 | 支持（SE 侧 Address Library ID） |
| Skyrim AE 1.6.1170 / 1.6.1179 / 1.6.640 等 1.6.1130+ | 支持（AE 侧 ID） |
| Skyrim VR | 不支持 |

要求 Address Library for SKSE Plugins。

## 安装

1. 用 mod 管理器安装本包（SKSE/Plugins/OutfitSystemNG.dll、Scripts/*.pex、SkyrimOutfitSystem.esp、翻译）；若旧版本留下 `SkyrimOutfitSystemNG.dll`，**必须删掉**（两个名字同时存在会双加载）。
2. 可选安装 **SKSE Menu Framework 3.18 或更新版本**：没有它插件照常工作（幻化、热键、Papyrus API 可用），只是没有设置菜单。3.18 与 3.23 均已实测手柄正常；3.9 等旧版在自定义窗口里收不到手柄，升级框架即可，不需要换 DLL。
3. 进游戏打开菜单框架（默认 F1），选择 Skyrim Outfit System 分类。

## 功能

### 保留自原版
- 套装由任意护甲组合而成，可收藏、重命名、导出/导入 JSON（**结构与原版 `SkyrimOutfitSystem\OutfitSystemData.json` 完全一致**，两版之间可直接互导）。
- 逐槽位策略（12 个内建 4 字符策略 + blanket 策略）。
- 13 种状态自动换装（战斗、城市、城镇、地下城、世界，各含晴/雨/雪）。
- “黄金件”例外（默认龙裔 DLC 龙鳞护甲）永远显示真实外观。
- Papyrus API（SkyrimOutfitSystemNativeFuncs）与原版命名一一对应。

### 本移植新增
- **设置菜单改用 SKSE Menu Framework**（Quick picker / Outfits / Actors / Settings 四页），不再依赖 SkyUI MCM；旧 MCM 脚本 SkyOutSysMCM 保留为空壳只为兼容旧存档 quest 绑定。原版 MCM 的细节功能已逐条搬到菜单里（含套装编辑器：从背包/穿戴/FormID/全表搜索添加护甲、槽位冲突确认、32 槽逐槽策略、blanket 策略），对照表见 `docs/MCM_PARITY.md`。Settings 页可直接改两个热键、随机换装的过滤条件、法术行为、兼容开关与调试日志，**改动立即写回 `Data/SKSE/Plugins/SkyrimOutfitSystemNG.ini`**。
- **1000+ 套装浏览**：名字搜索、仅收藏过滤、分页（每页 5–500 可调）、双击应用、行内收藏/删除/重命名。
- **随机换装**：默认 Ctrl+Shift+O，可只从收藏挑、可排除当前套装；菜单里也有 “Roll now”。
- **定点兼容：Procedural Armor Damage（PAD）**：不做任何补丁。PAD 靠“背包里真实穿着（ExtraWorn）+ 场景里找到那件护甲的模型”判定可撕件；本插件换上幻化外观后会如实把真实护甲写回 biped 记录，所以 PAD 的门禁照常通过，撕的是你**看得见**的那层 mesh，损伤记在真实护甲上（符合“数值仍按真实护甲”的设定）。**没有真实护甲打底的槽位 PAD 永远撕不到**（背包里没有那件护甲，它无处记损伤）——此时日志会打一行 `PAD compatibility: <actor> shows pieces over slot mask 0x… with no real armour underneath`，排障时点 Settings → Mod compatibility 的 **Log slot report** 按钮，日志会逐槽列出「幻化显示什么 / 真实穿着什么」。注意 PAD 自己的 “Tracked armors” 页只列**已经受过伤**的护甲副本，列表为空只说明还没撕过，不代表它没看到装备。
- **定点兼容：Advanced Nudity Detection（AND）**：不做任何补丁、不改它的代码。AND 的判定结果发布在阵营上（AND_NudeActorFaction / AND_ToplessFaction / AND_BottomlessFaction），本插件按幻化后的覆盖情况写阵营等级，AND 自己的 Papyrus 接口、对话条件与其它读阵营的 mod 都会跟着变；幻化成空套装时三项都会变红。阵营按 EditorID 解析，AND 升级只要不改 EditorID 就继续有效，找不到时只记日志并退回原版判定。
- **原生 Papyrus 新函数**：RandomOutfit、GetOutfitCount、GetOutfitNameByIndex、SearchOutfits、OpenQuickPicker / CloseQuickPicker / IsQuickPickerVisible、IsQuickSlotRandom / SetQuickSlotRandom。
- **快速选择窗口**：原生弹窗（搜索 + 仅收藏 + 分页 + **每页数量可调且记住**），默认热键 Ctrl+Shift+L，默认 640×800 屏幕居中，**拖过的位置与尺寸会写回 ini、重启后保持**；“Change Outfit” 法术与菜单里的 Quick picker 页打开的是同一个窗口。**全键盘/手柄可操作（手柄需 SMF 3.18+；旧版由 1.5.6 的 raw fallback 兜底）**：`W`/`S`、`↑`/`↓`、手柄十字上下选择（点按单步、长按 0.22 秒后加速），`A`/`D`、`←`/`→`、手柄十字左右翻页，`E`/`Enter`/手柄 A 换上，`R`/手柄 Y 随机换一套，`X`/手柄 X 取消幻化，`Esc`/手柄 B 关闭；打开时焦点落在当前穿着的套装上，随机后焦点跟到抽中的那套。底部还有 **Remove outfit（取消幻化）** 按钮，与 X 键等价。不再需要 UIExtensions，也不受 Papyrus 列表菜单 ~100 页限制。法术默认就弹这个窗口（想改回随机换装：菜单 Settings → Random outfit 勾选 “The "Change Outfit" power rolls a random outfit”，或 ini `[RandomOutfit] QuickSlotRandom = on`）。
- **`.tri` 形变跟随支持（1.5.28，待实机验证）**：规范化 meshes 路径，按实际 addon + sex + 1P/3P 解析资源，补充可读的 `NiStringExtraData("BODYTRI")` 目标，依赖 RaceMenu 自己的 morph 遍历；有合适接口时可额外重放。自动刷新仅排队 `RequestBake`，不再摘幻化再穿回，不改基础钩子与身体槽。可读资源 N/M 只证明路径可打开，不证明 TRI shape 匹配或顶点移动；无接口重放不能保证实时，不承诺“边拖边变”已修好。
- **切换幻化时重置 SMP（Faster HDT-SMP）**：Settings → Mod compatibility 勾选 “Reset SMP physics when the outfit changes”（ini `[Compatibility] AutoResetSMP`，默认 off）。每次换装只对**换装的那个角色**调用 FSMP 的 `DynamicHDT.ResetPhysics(actor, false)`（温和 soft reload），不会全局 reset，也不影响其他 NPC。没装 FSMP 时开关无效但不报错，菜单会显示检测结果。
- **SexLab / OStim 场景套装**：Settings → Mod compatibility 勾选 “Wear <current outfit>_sex during SexLab / OStim scenes”（ini `[Compatibility] SceneOutfitSwitching`，默认 off）。场景开始时，如果当前幻化名已以 `_sex` 结尾就不变；否则查找“当前名称 + `_sex`”，找到就换上、找不到就保持；场景结束后恢复进入前的套装（若玩家中途手动换过则不覆盖）。
- **外置可编辑翻译文件**：`Data\interface\translations\SkyrimOutfitSystemNG_<language>.txt`，**一个语言一个文件**（随包带 `_english.txt` / `_chinese.txt`，UTF-16LE，各 248 条）。Skyrim 传统格式 `$英文原文<TAB>译文`，也接受 UTF-8 与 `key=value`。首次运行若目录里没有语言文件会自动写出全量模板；改完点 Settings → Language 的 **Reload the language files** 即生效，删掉某行会回退到内置词典，所以加/改/裁翻译都不用重新编译。**多一种语言** = 复制一份改名（如 `_german.txt`），重启后自动出现在语言下拉里，不需要改插件。格式细节见 `docs/I18N.md`。
- **菜单中英双语**：Settings → Language 可切 自动（跟随游戏 sLanguage）/ English / 中文，改动立即写回 ini `[UI] Language`；左侧菜单节点标题也走翻译（这部分需重启游戏才刷新，框架会缓存节点标题）。中文字形由菜单框架提供：`Data\SKSE\Plugins\SKSEMenuFramework.ini` 里 `[Fonts] EnableChinese = true` 且 `Data\SKSE\Plugins\Fonts\CN.ttf`（或 PrimaryFont 指定的字体）存在时才会切到中文，否则界面保持英文并在日志说明原因（避免满屏方块）。不做任何字体注入或 hook。
- **钩子安全预检**：Address Library ID 缺失或目标函数根本不在宿主函数里时只记日志并跳过该钩子，不会崩游戏。1.5.22 起**没有任何字节偏移**：`REL::RelocationID(seID, aeID)` 只用来定位宿主函数，站点靠在该函数体内扫「`E8` 且 `rel32` 等于目标函数地址」确定（1 条采用、多条钩第一条并留日志、0 条报错并列出全 `.text` 调用点与距离）。`ShimWornFlags` / `CustomSkinPlayer` 的壳代码只碰 `rcx`（`InventoryChanges*` → `owner`），不假定 actor 在哪个寄存器。`CustomSkinPlayer` 钩不到站点时幻化**不再关闭**：改由主线程延迟任务贴件（`MarkAttachPending`，FormID 100 ms 节流）；只有「藏真甲」的 `DontVanillaSkinPlayer` 装不上时才会关掉幻化并显示真实护甲，日志 `critical` 一行说明。
- **独立 trampoline**：私有 64 KB 内存块（在 .text ±1 GB 内分配），不依赖 SKSE branch pool。

## 配置文件

Data/SKSE/Plugins/SkyrimOutfitSystemNG.ini（缺失时用随包默认值，不覆盖用户修改）。读取顺序：先 Data/SKSE/Plugins 下这份，再 My Games/<game>/SKSE/SkyrimOutfitSystemNG.ini（可用于个人覆盖）：

[Customization] NewOutfitDefaultBasePolicy = XXOO / NewOutfitSetDefaultSlotPolicies = on
[Debug] ExtraLogging / InstallHooks
[RandomOutfit] Hotkey = ctrl+shift+O / QuickPickerHotkey = ctrl+shift+L / FavoritesOnly / ExcludeCurrent / QuickSlotRandom（off = 法术弹快速选择窗口，默认；on = 法术随机换装）
[Compatibility] GoldenItems = Dragonborn.esm:00021739 / AdvancedNudityDetection = on / ProceduralArmorDamage = on / AutoResetSMP = off / SceneOutfitSwitching = off
[UI] Language = auto（auto 跟随游戏语言，也可写 en / zh / 任意语言文件名后缀） / OutfitListWidth = 470 / OutfitPageSize = 50 / QuickPickerPageSize = 20 / QuickPickerX / QuickPickerY / QuickPickerWidth / QuickPickerHeight（窗口几何由插件自动写回；删掉这四项即恢复居中 640×800）

日志：Documents/My Games/<game>/SKSE/SkyrimOutfitSystemNG.log。

## 从源码构建

见 docs/BUILD.md。简述：VS2022 + CMake >= 3.21 + vcpkg（x64-windows-static），产物自动拷到 dist/SKSE/Plugins/。

## 目录

src/cpp/ 原版 C++ 层；src/core/ 取代 Rust crate 的 C++ 数据层；src/papyrus/ 脚本源码；mod_files/ ESP+ini+翻译；dist/ 交付目录；docs/ 文档。

## 从旧版本升级

1. 直接用新包覆盖安装（DLL 名不变：`SkyrimOutfitSystemNG.dll`）。
2. 首次读取旧存档时日志会出现 `Migrating a vN record ...` 与 `Migrated co-save vN: ...`，之后存档会写回 JSON 版本 7。
3. 1.0.1 修复了「载入存档卡在载入界面」的根因（服务层互斥锁未释放），旧版本的卡死不需要删除存档。
4. 1.0.2 必须整包覆盖：上一版漏打包了 SkyrimOutfitSystemNativeFuncs.pex，只换 DLL 不会恢复 Papyrus 原生函数；覆盖后旧存档里的套装与指派不受影响。
5. 1.0.3 建议整包覆盖：脚本 SkyOutSysQuickslotEffect.pex 与 SkyrimOutfitSystemNativeFuncs.pex 都有改动（法术改为弹快速选择窗口、新增 IsQuickSlotRandom/SetQuickSlotRandom），只换 DLL 会导致法术行为与菜单设置对不上。
6. 1.1.0 整包覆盖：感知功能（重绑 Actor.GetWornForm / WornHasKeyword）已移除，改为 PAD / AND 定点兼容；`IsPerceptionEnabled` / `SetPerceptionEnabled` / `GetPerceivedArmor` 三个 Papyrus 函数不再存在，ini 里的 `[Perception]` 段与 `InstallPerception` 也失效（改用 `[Compatibility] AdvancedNudityDetection` / `ProceduralArmorDamage`）。旧存档不受影响，套装与指派照常读取。
7. 1.2.0 建议整包覆盖（脚本未变，只需换 DLL 与 ini）：新增菜单语言切换与 PAD 槽位诊断，`SkyrimOutfitSystemNG.ini` 多了 `[UI] Language` 段。
8. 1.3.0 建议整包覆盖：SMF 菜单补齐原版 MCM 的全部细节功能（套装编辑器、Apply to 目标选择、附近角色添加、快捷槽法术开关），`SkyrimOutfitSystemNG.ini` 多了 `[General] QuickslotsEnabled`；`SkyOutSysMCM.pex` 重新编译，补回了原版脚本对外提供的 `GetModVersion()` / `GetVersion()` / `GetQuickslotManager()` 三个接口（只有第三方脚本会调用它们，不装也能玩）。旧存档与 ESP 不需要换。
9. **1.4.0** 整包覆盖：新增可编辑翻译文件 `SKSE/Plugins/SkyrimOutfitSystemNG_i18n.txt`（首次运行自动生成）；`SkyrimOutfitSystemNG.ini` 的 `[UI]` 段多了 `OutfitListWidth` / `OutfitPageSize` / `QuickPickerPageSize`；快速选择窗口改为自绘居中窗口并支持全键盘/手柄操作；`Custom()` 现在会把 `BIPOBJECT.item` 还原成真实护甲，PAD（Procedural Armor Damage）终于能撕到幻化外观。旧存档、ESP、Papyrus 脚本都不需要换。
10. **1.4.1** 建议整包覆盖：翻译文件从 `SKSE/Plugins/SkyrimOutfitSystemNG_i18n.txt` 换成 `Data\interface\translations\SkyrimOutfitSystemNG_english.txt` / `_chinese.txt`（旧文件可以删掉，插件不再读它）；`SkyrimOutfitSystemNG.ini` 的 `[UI]` 段可能自动多出 `QuickPickerX/Y/Width/Height`（你拖动快速选择窗口后才会写）；修复了 v4 老存档槽位策略被误认成 `XXOO`（始终使用套装）的迁移 bug；Settings 页新增 **Export / Import outfits to OutfitSystemData.json**，结构与原版一致。旧存档、ESP、Papyrus 脚本不需要换。
11. **1.4.2** 建议整包覆盖（脚本、ESP、旧存档都不用换）：快速选择窗口改为自己开窗 —— 位置/尺寸真正生效、标题不再显示 “Debug”、ini 里的 `QuickPickerX/Y/Width/Height` 有效；长按首次延迟 0.40→0.22 秒；`OutfitSystemData.json` 的策略字段现在认中文标签（“需要已装备（槽位有装备时才显示套装）”这类也能正确导入）；套装编辑器的槽位名带编号（`头部（槽位 0）`）；中文策略文案的“套装”改为“幻化”。同时请更新 `Data\interface\translations\SkyrimOutfitSystemNG_english.txt` / `_chinese.txt`（词典 224 条不变，但 7 条中文措辞改了）。
12. **1.4.3** 建议整包覆盖（脚本、ESP、旧存档都不用换）：槽位编号从内部索引（`头部（槽位 0）`）改成 CK / xEdit / 游戏里显示的号（`头部（槽位 30）`、`盾牌（槽位 39）`、`FX（槽位 61）`），32 个槽位名按官方对照表重写（`项链`、`未知 (一般来说是 面部)` 等）；`OutfitSystemData.json` 导入导出全面对齐原版 v0.6.x —— `slotPolicy` / `slotPolicies` 都用数字枚举（`"slotPolicy": 2` = 需要已装备、`5` = 始终使用幻化、`8` = 穿透），导入仍兼容四字符码/翻译键/中英标签。请同时更新 `Data\interface\translations\` 下两份语言文件（槽位名改了）。

13. **1.4.4** 建议整包覆盖（脚本、ESP、旧存档都不用换）：Outfits 列表的 **Delete** 现在真的会删（弹出确认条，删除后同步清掉所有 actor 与状态引用）；套装编辑器加了横向滚动条，长槽位名不再挡住按钮；默认日志只保留生命周期行，诊断行移入 **Verbose logging**；地点/状态自动切换改由 SKSE 原生事件检测（不再等 Papyrus 的 10 秒轮询），`SkyOutSysAutoSwitchTrigger.pex` 换成空实现；**状态套装每个下拉新增 `<random>`（`<随机>`）**，进入该状态时从套装里随机抽一套（遵守“仅收藏”与“排除当前”），离开再回来会重抽。请整包更新 Scripts 里的 `SkyOutSysAutoSwitchTrigger.pex` 与两份语言文件（233 条）。
14. **1.5.0** 建议整包覆盖（ESP / 旧存档不用换）：Outfits 列表的 Wear/Delete 按钮重新布局，不再被整行 Selectable 抢点击；快速选择窗口当时加了 `NoNavInputs` / `NoNavFocus` 想让手柄只保留一个焦点（**1.5.4 已移除**，因为会让 SMF 主菜单的手柄导航整体失效）；新增两个默认关闭的兼容开关 `[Compatibility] AutoResetSMP`（逐角色重置 Faster HDT-SMP）与 `SceneOutfitSwitching`（SexLab / OStim 场景自动换 `_sex` 套装），设置页 Mod compatibility 可勾选；词典 226 → 233 条，请同时更新 `Data\interface\translations\` 下两份语言文件。
15. **1.5.1** 建议整包覆盖（脚本 / ESP / 旧存档都不用换）：这是一次纯性能与健壮性更新——菜单列表按 revision 缓存、护甲搜索缓存、槽位/策略缓存、短时间持锁、设置保存节流；同时修复了重命名/改收藏后列表可能不刷新、页码越界、热键在文本框松开后卡住、快速选择窗口跨线程刷新等问题。中文翻译中的“套装”统一改为“幻化”，请同时更新两份语言文件（仍 233 条）。
16. **1.5.2** 建议整包覆盖：这是第二轮无人值守审计，重点修线程边界与边角崩溃——AutoSwitch / 热键改为主线程排队，输入 sink 不再读 ImGui；菜单增加玩家与显示名空值防护；状态勾选/状态套装修改后立即应用当前状态；删除套装即时失效快选缓存；快选/Outfits 页改页大小后即使不打开 Settings 也会落盘；修复 OStim 与 SexLab 场景重叠、搜索字符串分配、页内 vector 与 label 复制等性能点。翻译仍 237 条（1.5.3 起），无需替换语言文件。

17. **1.5.3** 建议整包覆盖：第三轮无人值守审计，修 Papyrus `DeleteOutfit`/`OverwriteOutfit` 后不刷新外观、只有状态套装时战斗/死亡/地点不切换、仅收藏且唯一收藏就是当前套装时随机无反应、坏 co-save / 坏 JSON 抛异常、金件集合并发读；同时移除 `/MP` 解决大工程页面文件不足的 C1076/C3859。词典去重后 **237 条**，请同时更新两份语言文件（若不替换，新增的 12 条界面文案会回退成英文）。
18. **1.5.4** 修复快速选择窗口让手柄导航全局失效的问题（**1.5.6 更正**：实机确认 1.5.4 + SMF 3.9 仍失效，升级 3.18 或 3.23 后恢复；3.18 已正常，3.23 不是分水岭。3.9 的窗口手柄处理是主因；1.5.4 的 NoNavInputs 修改保留但不是充分修复）：1.5.0 起快选窗带有 ImGuiWindowFlags_NoNavInputs，ImGui 1.90 会因此把整个上下文的 io.NavActive 置为 false，连 SMF 主菜单也收不到手柄。1.5.4 去掉该窗口标志，改为在快选窗正文前后压入 ImGuiItemFlags_NoNav，只让快选窗内的控件不参与 ImGui 导航。OStim / SexLab 场景换装本身未改；日志会以 info 级别打印期望的 `当前套装名_sex`。

19. **1.5.5** 兼容性收尾：实机确认 SKSE Menu Framework 3.9 升级后手柄恢复（3.18 与 3.23 均正常），1.5.4 的代码无需改动；1.5.5 额外把 BlockUserInput 显式置 true，并加入 RegisterInpoutEvent 原始手柄兜底（1.5.6 起只在框架低于 3.18 时启用，3.18+ 不注册，避免吞掉框架自己的事件）。

20. **1.5.6** 更正版本门控：用户实测 **SMF 3.18 下 1.5.4 的快速选择窗口手柄已正常，3.23 不是分水岭**；上游 3.14.0 引入 GamepadNavigation 并修复 gamepad 不可用的回归。1.5.6 把 raw fallback 阈值从 3.23 下调到 3.18：3.18+ 交给框架自身翻译，只有 3.9 等更旧版本才注册 raw 回调。**升级建议：SMF 3.18+ 与 1.5.6；如果手柄仍异常，先看日志里的 Menu: SKSE Menu Framework <版本>。**

21. **1.5.7** 建议整包覆盖：快速选择窗口新增 **X 键取消幻化**（键盘 `X` / 手柄 `X`，与 Remove outfit 按钮同一个 helper）；修复带 `.tri` 形变的幻化装备在 OBody、RaceMenu 滑块或游戏内换身形预设后不实时刷新的问题——新增 `MorphRefresh` 轮询 RaceMenu `BodyMorph` 签名，变化时强制清空幻化槽并重建 partClone，再延迟 `ApplyBodyMorphs`。未装 RaceMenu 不受影响。两项均待实机验证。

22. **1.5.8** 修复套装编辑器右侧 Body slots 的“移除”按钮点击无反应：确认条原来固定画在编辑器顶部，滚到槽位列表时看不到；现在改为在被点击行内显示“移除 / 取消”，并把按钮位置按可视宽度 clamp，长护甲名不会再把它挤出子窗口。删除成功会写 `Outfit editor: removed ...` 的 info 日志。

23. **1.5.9** 修复 OBody 换身体预设后只有带身体参照的 32 槽上衣刷新、裤子等其他幻化件仍穿旧模型导致穿模：强制重建范围从 applySet 扩大到整个 displaySet 的并集，真实穿戴但属于显示集的件也会 ClearBipedPart 后重新 ApplyArmorAddon。开 Verbose logging 可看 `Custom: force-rebuilding ...`。

24. **1.5.10** 修复无 RaceMenu 环境下 OBody 换预设后整套幻化仍不刷新：`MorphRefresh` 增加 OBody 4.4.0+ 插件 API 后端，轮询 `GetPresetAssignedToActor` 的预设名签名；OBody-only 时先 `ApplyOBodyMorphsToActor` 再触发 displaySet 全量重建。日志应出现 `MorphRefresh: OBody plugin API v1 acquired` 与 `MorphRefresh: OBody is ready`；**仍需 OBody 4.4.0+**，未实机验证。

25. **1.5.11** 修复 OBody 换身体预设后衣服与身体模型整体消失（只剩头部/手）：强制重建原来把第一、第三人称两套 biped 都清空，第二次 Custom 又把第一次刚重建的那套清掉；现在只清当前 Custom 对应的 ActorWeightModel。日志开 Verbose logging 仍应看到两条 `Custom: force-rebuilding ...`，但外观应保持完整；未实机验证。

26. **1.5.12** 修复 OBody 换预设后只有上衣跟随新身形、裤子/鞋子/头发/发饰仍穿模：签名变化后除立即重建，还会在 **500 ms 后**再重建一次，等 OBody 的 `ApplyOBodyMorphsToActor` 真正生效；OBody-only 时重建后也会重放整套 morph。顺带修好 1.5.97 上 RaceMenu 应答偏晚的问题——RaceMenu 接口现在每 2 秒重试，最多 30 次。开 Verbose logging 可看 `MorphRefresh: rebuilding the illusion of ... after the body morph provider settled.`；未实机验证。

27. **1.5.13** 修复「OBody 换预设后仍穿模、连按 Z 重穿当前套装也不刷新」：`Custom` 现在也看 `OutfitService` 的 revision —— 套装被新建/编辑/改派后 2 秒内一定全量重建（清槽 + 重贴 displaySet），所以 Z 键、快选窗按 E 都能真正刷新；OBody 的延迟重建改为 400 ms + 1400 ms 两段，强制窗口 4 秒。另加 debug 诊断 `Custom: <Armor> slot .. clone 0x...`，可直接看出槽位几何有没有换。

28. **1.5.14** 修复「换身形后幻化件仍穿模 / 按 Z 重穿也不刷新」：指派类接口补 `++_revision`（1.5.13 里 `outfit revision` 恒为 false），并且 `MorphRefresh` 现在会自动执行「先摘掉幻化、250 ms 后再穿上」的循环——也就是玩家此前必须手动做的「取消幻化再穿回」，因而 `.tri` 形变克隆会在新身形落定后重建。
29. **1.5.15**：幻化循环不再闪出原版装备——摘掉与穿回放进同一个主线程任务，中间不渲染任何一帧；按 Z 重穿当前套装即时生效。若某机型仍需间隔，用 `[Compatibility] ReillusionGapMs`（默认 0）。

30. **1.5.16**：Fantasy 栏（Outfits）底部新增 **Copy** / **Paste**，整套预设（名字、基础策略、32 槽单槽策略、全部部件）走系统剪贴板，格式与 `OutfitSystemData.json` 同结构；粘贴时重名自动加 `_copy` / `_copy2`，完成后左侧列表自动选中并滚到新套装。

31. **1.5.17**：兼容 **SLIF NG**（BodyInflationNG.dll，Nexus 192276）等膨胀框架 —— 新增它的只读查询后端（`GetModuleHandleA` + `GetProcAddress("SLIFNG_GetQueryInterface")`，纯 C 导出，绕开 SKSE 的 receiver 名字错位问题），每 250 ms 读 4 个规范膨胀键（belly / breast / butt / scrotum）的 `GetApplied` 并入形变签名；同时给 RaceMenu 与 OBody 的消息握手加了无名广播兜底（1.5.97 上 skee 常因名字错位收不到命名消息，日志里的 `Failed to dispatch message to skee` 就是它）。签名需静置 250 ms、同一角色两次幻化循环至少隔 600 ms，膨胀这种连续变化不会把画面刷爆。

32. **1.5.18**：修三条身形症状 —— ①RaceMenu 拖 Body Morph 滑块 / ②OBody NG 换预设 / ③SLIF 膨胀后，幻化件都要跟着变形。新增**与插件无关的几何签名**（直接采样两套 `BipedAnim` 的 partClone 顶点缓冲做 FNV），所以即使 RaceMenu 的 skee 接口一次都没接上（1.5.97 上常见）也能跟随；SLIF 的 10 个 morph 滑块（`PregnancyBelly` 等）也并入签名。同时把 1.5.13 遗留的 400 ms + 1400 ms 两轮冗余重建合并成一次 700 ms，OBody 换预设的刷新次数从 4 次降到 3 次（不再那么卡）；循环结束后有 2.5 秒静默窗口，不会自己把自己再触发一轮。未实机验证。
33. **1.5.19**：三条身形症状的二次修复 —— skee 握手**永不放弃**（心跳 5 秒 ×8 次后每 30 秒一直试到会话结束，`kPostLoadGame` 与每次真正要用接口前再试；失败时打印 skee64.dll 是否在进程内，区分「没装」与「装了不答」）、几何探针改为**递归采样** `partClone` 子树（1.5.18 只测 partClone 本身，容器节点全部落空 → 探针恒 0）、变化先交给 RaceMenu/OBody **直接刷一次**（provider-first，350 ms 后校验，最多再等 4 × 350 ms），成功时完全不摘幻化（不露真甲、不卡），未动才回退幻化循环；删除 1.5.18 的 700 ms 二次重建。新 ini 键 `[Compatibility] MorphProviderFirst = 1`。

34. **1.5.20**：幻化件真正跟随身形（m00002 / m00270）。真因：幻化 clone 由插件直接 `ApplyArmorAddon` 重建，**不经过 skee 的 `AttachBipedObject` 钩子**，节点上没有引擎生成的 `BODYTRI`，而 skee 的 `MorphCache::ApplyMorphs()` 找不到 `BODYTRI` 就整棵子树跳过 → RaceMenu / OBody / SLIF 写多少遍都写不到幻化件，1.5.19 的 provider-first 因此只能回退幻化循环（631 ms 露原版）。修法：新增 MorphPush 子模块 —— 重建后按 ARMA `bipedModels[性别].GetModel()` 推导 `.tri` 路径（去 `.nif`、先试去 `_0`/`_1`、`BSResourceNiBinaryStream` 实测存在、按 FormID+性别缓存）并给槽节点挂 `NiStringExtraData("BODYTRI")`（value 用引擎堆 `RE::malloc`）；订阅 skee v5 `AddMorphShapeCallback` 与 OBody `Obody_ApplyMorph`，回调里只标脏（`ApplyMorphs` 持锁，重入即死锁），主线程再 `ApplyVertexDiff(…, false)` 幂等重放；新增 `AbsorbOwnWrite()` 把自家写入吸收成新基线并开 1.2 s 静默窗，防止轮询误判又去摘幻化；skee `IBodyMorphInterface` 声明补齐到 v5 全 23 槽（原先少 `rootNode` 形参、`AddMorphShapeCallback` 会落到错误槽位），`GetVersion() < 5` 不装回调，握手依次试 `skee64` → `skee` → 广播。

35. **1.5.21**：修 1.5.20 的「幻化全没了、只剩裸体」（m00746）。日志里 `CustomSkinPlayer` 站点（SE `24231 + 0x81` = rva `0x364301`）的字节是 `E8 E2 CD C7 FF`，解出的目标在模块外 —— 这份 exe 该函数内部布局与记录偏移不同，钩子被安全检查禁用；而 `DontVanillaSkinPlayer` 仍在藏真护甲，幻化件又只能由 `CustomSkinPlayer::Custom()` 贴上去，于是全裸。修法：`ResolveSite` 支持自定位（±0x800 内唯一 `E8` 到 `ExecuteVisitorOnWorn` → 采用并记 warn；窗口内没有但全 `.text` 唯一调用点 → 采用；多候选拒绝并留证），只有 `CustomSkinPlayer` 传窗口；新增幻化总开关 `SetIllusionDisplayEnabled`（`atomic_bool`，fail-closed），两个皮肤钩子没都装上就关掉幻化、`ShouldOverrideSkinning` 恒 false，原版流程照跑 → 看到**真实护甲**而不是裸体，`critical` 一行说明；`ShouldOverrideSkinning` 在 `skyrim_cast` 前用 `VirtualQuery`（`IsReadableObject`）挡坏指针；装钩子前打印 `SkyrimSE.exe` 版本/大小/写入时间/`base`/`.text` 范围，失败时打印站点 ±0x10 字节窗口与全 `.text` 调用点统计。

36. **1.5.22**：修「1.5.21 装上后幻化依旧失败」（m01170），并把钩子层彻底改成与运行时无关。根因：五个站点偏移全部抄自上游 1.5.73 的注释，而 Address Library 只保证**函数入口**；`24231` 在 1.5.97 的入口是 rva `0x364280`，下一条地址库条目只比它大 `~0xD0`，`+0x81` 落在函数中部却是垃圾字节。改法：新增 `Hooking::FindCallInFunction(hostId, targetId)` —— 在宿主函数入口后 `0x800` 字节内逐字节扫 `E8`，`rel32` 精确等于目标（或经一跳 thunk 到达）即候选；`SiteOffset()` 与所有偏移常量删除。壳代码去掉寄存器假设（`ShimWornFlags` / `CustomSkinPlayer` 只保存 `rcx`，actor 由 `inventory->owner` 取；`DontVanillaSkinPlayer` 的 `r13` 与 `FixEquipConflictCheck` 的 `rdi`/`rbx` 属调用约定固定事实，保留）。`CustomSkinPlayer` 扫不到站点时不再关闭幻化：`MarkAttachPending` 按 FormID 100 ms 节流入队，`SKSE::GetTaskInterface()->AddTask` 在主线程 `DrainAttachPending()` → `Custom(actor, nullptr)`（对 `{false,true}` 两套 biped 各贴一次）；总开关只要求 `DontVanillaSkinPlayer`。仍是同一份 `Hooks.cpp` + 单张 `REL::RelocationID` 表，`REL::Module::IsAE()` 只出现在注入机器码本身不同处。
37. **1.5.23**：修「1.5.20 起底层幻化乱套」并恢复 1.5.17 的行为（m01836 / m01837）。用户实测 1.5.17 全功能正常、只有 `.tri` BodyMorphs 不跟随，说明 1.5.20 新增的「站点 `E8` 目标必须等于 `InventoryChanges::ExecuteVisitorOnWorn`」校验把 1.5.17 一直可用的成员调用判死了（那处 `E8 E2 CD C7 FF` 解出的目标在模块外）。修法：新增 `Hooking::FindCallInFunctionOrOffset` —— 先按 1.5.22 扫描，0 命中时回退到 `entry + legacyOffset`（SE `0x81` / AE `0x1EF`，1.0.0 起的历史站点），仅当 `InText(site,5)` 且首字节 `E8` 才安装并 warn `the site this hook has used since 1.0.0 ...`；历史站点也不是 `E8` 时才放弃。只有 `CustomSkinPlayer` 用这个例外，其余四个钩子仍纯扫描。幻化总开关恢复成对判定（`DontVanilla && CustomSkinPlayer`），只装一半时整条幻化关闭并 critical 提示 —— 看到的是真实护甲而不是裸体。1.5.22 那条「display set is attached from the deferred pass」的 active 文案已删除。
38. **1.5.24**：修「1.5.23 装上后只显示头手、切套装时原装备 46 槽外露」（m02035）。真因一：1.5.20 起贴件入口只传 `InventoryChanges*`，模型用 `reinterpret_cast<RE::ActorWeightModel*>(&actor->GetBiped(fp))` 造出来，而 `RE::ActorWeightModel` 在 CommonLibSSE-NG 里只有前向声明 —— `ApplyArmorAddon` 全部拒绝，日志是五条 `slot NN clone 0x0`。真因二：`fullRebuild` 先 `ClearSlots(displayMask)` 再重贴整份 displaySet（含原版通道已贴好的真实装备件），旧槽离开 displaySet 时还「还原真甲」。修法：壳代码回到 1.5.17 的寄存器契约（`rbx` = 被蒙皮对象、`rdi` = 引擎的 `ActorWeightModel*`），只贴 displaySet 里未真实穿戴的件、不再清空重贴、离开 displaySet 的槽只清空不还原真甲；`ClearSlots`/`SlotClone` 改走 `ModelBiped()`（只接受该 actor 的两套 biped 之一），`ApplyArmorAddon` 被拒时打 5 秒节流 warn。
39. **1.5.25**：修「1.5.24 幻化衣服有了、身体没了」（m02242）。真因：1.5.24 为了不让「46 槽外露」，对离开幻化集的槽调用 `ClearSlots` → `RE::BipedAnimAugments::ClearBipedPart`，还把 `BipedAnim::objects[bit]` 的 `item` / `addon` / `part` 置空 —— 那是引擎给该槽维护的唯一条目（含引擎自己的皮肤/身体部件），清空后只要装备栏不变，引擎就不会重建，于是身体（CK 槽 32，掩码 `0x4`）永久空模型，脱 32 槽护甲、切空套装都救不回来。现在删除 `ClearSlots` / `SlotClone`：离开幻化集的槽只打 `Custom: N slot(s) left the display set (mask 0x…); left to the engine for …`，原样交回引擎；另外每个贴过的槽打一行 debug 状态 `Custom: … slot NN item … addon … part … clone …` 便于取证。

40. **1.5.26**：**【历史结论已纠正：握手见顶部；N/M 不充分，不代表实机修复】** 修「幻化件不跟随 RaceMenu 的 Body Morphs」（m00002 / m00270 / m02536）。1.5.20–1.5.25 把「先拿到 skee 的 `BodyMorph` 接口」当成前提（`BakeIllusion()` 开头 `if (!g_api || ...) return kSkipped;`），而用户机器的 `skse64.log` 证明该接口整局都拿不到：我们的 `0x9E3779B9` 广播恒投给 24/35/39/45/66/91/95/140 这 8 个「在 `kPostLoad` 投递循环中间才注册 catch-all」的插件，skee(132) 与 OStim(99) 是加载期注册的，永远不在收件集里（定时器任务里发的也一样）。修法：给每个幻化克隆件**无条件**贴 `.tri` 目标 —— skee 每次 `ApplyBodyMorphs`（RaceMenu 拖滑块、OBody 换预设都会调）都会遍历每个 biped 槽的 `data.object` 并在子树里找 `NiStringExtraData "BODYTRI"`，RaceMenu 自己就会 morph 我们的克隆；接口降级为加分项（即时 `ApplyVertexDiff` 重放 + `MorphShapeCallback`），握手改由 `QueueProviderRetry()` 在主线程任务里发（不再在皮肤钩子/消息回调里同步 `Dispatch`）；几何兜底探针新增 `HashSkinnedShape()` 读 `NiSkinPartition` 的 `rawVertexData`（此前只认 `BSDynamicTriShape`，蒙皮网格根本采不到）。新日志：`MorphRefresh: <FormID> carries a .tri morph target on N of M cloned slot(s) … no interface needed.`（每角色一次）。
41. **1.5.27**：**【历史结论已纠正：握手见顶部；N/M 不充分，不代表实机修复】** 修「1.5.26 装上一个 `.tri` 目标都没贴上」（m02992）。日志里 `MorphRefresh: … has no BodyMorph interface; 0 .tri target(s) of 5 slot(s) stay armed …` 出现 5 次、整局 0 条 `carries a .tri morph target on`。真因是路径推导用了 `armor->GetArmorAddon(race)`：它只回答「ARMA 的 race/additionalRaces 是否命中该种族」（`TESObjectARMA::IsValidRace`），自定义种族/套装未列种族/引擎走默认种族回退时返回 null ⇒ 路径为空 ⇒ 连贴都不贴；而同一份日志的逐槽转储里 `addon` 全部非 0，说明引擎自己解析得好好的。修法：①`BodyTriPathFor(armor, addon, race, female)` 优先用 `biped->objects[i].addon`，`GetArmorAddon(race)` 仅兜底、查不到时不写缓存；②`TriCandidates()` 一次试四个名字；③`.nif` 自带的 `BODYTRI` 也计入目标；④每个护甲/性别一条 debug（`uses .tri <file> (from the armour addon the engine attached)` / `has no .tri beside it … Probed: a, b, c, d.`）；⑤新增 `g_armed`：克隆件已武装时不再 `CycleIllusion`（消除 1.5.26 日志里 5 次 `taking the illusion off for one engine pass` 的闪原版）。新日志：`… carries a .tri morph target on N of M cloned slot(s)` 里 `N` 应等于幻化覆盖槽数。

42. **1.5.28**：修正 1.5.27 的双 meshes 前缀探测与 BODYTRI 误计数，分离实际 addon/sex/1P/3P 缓存，保留有效 biped 回调、仅 selfWrite 防重入，provider 前采几何签名，自动刷新改为 RequestBake（不摘穿）。尚未实机；详见顶部最新说明。

43. **1.5.29**：修"场景结束后幻化件残留、要再按一次键才刷新"（m05502）。1.5.25 起把所有"离开幻化集的槽"都只打 `left to the engine`，但当引擎那边没有真甲可重建（场景套装、非穿戴幻化件）时，我们上一套的克隆就没人拆——场景结束回普通幻化会停在旧外观。现在：①`Patches.cpp` 用 `AppliedState { displayMask; ownedMask; }` 记录"哪些槽里的克隆是我们放的、且没有真实穿戴物打底"，离开幻化集时只在"我们放的 + 无人真实穿戴 + 非皮肤槽 + 槽里仍有 `partClone`"四条同时成立才拆（`Custom: detached N illusion clone(s) whose slot left the display set …`），其余仍交回引擎；②`MorphRefresh.cpp` 主线程新增幻化几何对账（`IllusionMissingSlots` → `refreshArmorFor` 重建，300 ms 退避、最多 3 次），对账只认"幻化集说有、biped 槽里没有"，不认任何框架名字。基础幻化钩子与 1.5.25 的槽策略未动。尚未实机验证。

44. **1.5.30**：修「OStim/SexLab 场景里切 `_sex` 套装不显示，必须按一次 Tab/Z 才更新」与「场景结束回普通幻化不刷新」（m06712），**（其补跑修法已被 1.5.32 删除：实机无效）** 并按 m06781 把模块文件名改为 **`OutfitSystemNG.dll`**。真因不是调度器坏了，而是「幻化集已切换」不等于「渲染模型已更新」：一次装备 pass 只把 `addon`/`part` 写进 biped 槽，真正被渲染的克隆几何由紧随其后的 pass 物化 —— 菜单路径之所以灵，是开关菜单让引擎连跑十几轮 pass；脚本路径一次 pass 之后就没有后续 pass 了。修法：①`MorphRefresh::RequestOutfitPasses(actor)` 在每次切换后补跑 120 / 400 / 900 ms 三次装备 pass（主线程 `DrainOutfitPasses()`，幻化总开关关闭时不跑）；②`Features::RefreshActor()` 末尾统一调用它，`SceneOutfits` 两处改走 `Features::RefreshActor(player)`，与「点列表」共用同一条序列；③模块改名为 `OutfitSystemNG.dll`，插件身份（`Plugin::NAME`、日志文件名 `SkyrimOutfitSystemNG.log`、Papyrus 翻译前缀、存档标识）一律不变，**旧名 `SkyrimOutfitSystemNG.dll` 必须删除**（否则双加载）。基础幻化钩子、贴件语义、槽清理策略均未改动。尚未实机验证。

45. **1.5.31**：修「场景开始 / 场景结束都必须按一次 Tab/Z 才显示幻化」（m07050）。真因是 1.5.30 只重复写 biped 条目，从未让引擎重建被绘制的 3D 模型；**（其重建修法已被 1.5.32 删除：实机无效）** 新增 `OutfitSystem::rebuildActorModel()`（`Actor::Update3DModel()`）挂在随访链第 2 步，并把 `SceneOutfits` 的场景开始/结束改成调用 `Features::AssignOutfit()`（与「点套装列表」同一条函数）。钩子层、贴件语义、槽清理、`.tri` 推导均未改动。

46. **1.5.32**：场景套装回到「找对名字 → 切套装」（m07382 / m07424）。**删除** 1.5.30 的三次补跑装备 pass 与 1.5.31 的 `rebuildActorModel()`（两者实机均无效），场景开始/结束只调 `Features::AssignOutfit()`（= 点套装列表那条函数），事件改为游戏线程同步执行（与按地点/战斗切换同构），名字查找先试 `<当前套装>_sex` 再全名忽略大小写匹配；`_sex` 套装不再有任何专属槽位/时机规则。尚未实机验证。

47. **1.5.33**：场景套装回退到 1.5.29 的写法，并改成「按地点/状态切换」那套换装（m07666）。**回退** `src` 到 `v1.5.29`，撤掉 1.5.30 的补跑 pass、1.5.31 的 `rebuildActorModel()`、1.5.32 的 `Features::AssignOutfit()` 场景入口；**新增** `OutfitSystem::setOutfitByName()`，场景开始/结束都走「锁内指派 → 锁外 `refreshArmorFor()`」，与 `AutoSwitch::Evaluate()` 同构；**删除**场景专用的 SKSE 任务队列、`Tick()` 心跳与 `gc` 状态，事件改为 `ModCallbackEvent` sink 里同步执行。`AutoSwitch`（按地点/状态切换）本版一行未改。详见顶部最新说明与 `docs/DELIVERY.md` §4.61。

48. **1.5.34**：修「OStim 场景开始后幻化压根没切换」（m07842）。1.5.33 的 `OnGameThread()` 门禁把工作线程送来的场景事件整条丢弃（日志：三条 `arrived off the game thread; the scene switch is skipped.`）→ 本版改为「一次 `AddTask` 交接到游戏线程 → 统一 `Dispatch()` 入口」。换装序列、钩子层、贴件语义、槽清理、`.tri` 推导、DLL 文件名一律未改。

49. **1.5.39**：菜单三件（m09191 / m09426）—— ①逐槽策略编辑器展开状态改按套装名保存（旧全局布尔删掉），只展开被选中的那套；②新增「从 ESP 生成套装」（`src/core/PluginScan.*` 建加载顺序视图 + `src/core/EspOutfits.*` 按 32 槽分桶生成 `<名称>` / `<名称>_1`…，槽位策略统一「需要已装备」，可选自动收藏）；③新增「金件」页（`src/core/GoldenItems.*`，独立 JSON、左组右件、可增删、支持从 ESP 全量添加与按 FormID 添加单件）。**服装过滤只用于套装生成**：`PluginScan::IsOutfitArmor()` = 有 EditorID + 至少一个非 FX 槽位 + 至少一个 armor addon 有模型，分桶剔除 `kFxBit`；**金件不做这个过滤**（FX、无 EditorID 的件都能加）。引擎侧零改动。详见顶部最新说明与 `docs/DELIVERY.md` §4.63。
50. **1.5.40**（2026-11-21）：修 1.5.39 两处回归 —— ESP 列表为空（服装判据只看男性模型 + 列表按服装计数过滤）、金件页闪退（中英占位符顺序不一致被当 printf 格式串）；新增 `I18n` 占位符运行时护栏与 `PluginScan` 统计行。
51. **1.5.41**（2026-11-21）：修 1.5.40 的启动即闪退 —— 金件库 `std::mutex` 在同线程被重入加锁（`ImportText` 持锁后调 `TotalCount`），MSVC 抛 `std::system_error("resource deadlock would occur")` 且异常逃出 SKSE 回调；改递归锁 + `TotalCountLocked()`，并给启动加载与消息回调各加一道 try/catch 兜底。
52. **1.5.42**（2026-11-21）：修 1.5.41 报出的新崩溃 —— 删除幻化套装预设时闪退（m10183）。菜单分页切片在删除后仍用旧页码：`g_filtered.clear()` 后 `end = 0` 而 `begin > 0`，`end - begin` 的 `size_t` 下溢让 `std::vector::assign` 抛 `std::length_error("vector too long")`，异常逃出渲染回调把游戏带走。修法是先取 `total`、把 `begin` / `end` 都 `min` 到 `total`，并加 `tests/menu_page_slice.ps1` 守卫。引擎侧与金件存库零改动。
53. **1.5.43**（2026-11-21）：修金件页三处（m10387）—— 组行点不中（`Selectable` 尺寸 `(0,0)` + 右栏负宽覆盖左栏，改 `GoldenRow()` 显式宽高与双栏夹紧）、每次编辑都自动写盘（改 `g_goldenDirty`，只有「导出」按钮写盘并常显未保存提示）、light(ESL) 插件金件显示 `<当前加载顺序里没有>`（存 id 时把光索引一起存了，`LookupForm` 二次叠加 ⇒ 全 missing；新增 `PluginScan::LocalIdFor()` / `ResolveForm()` 按插件宽度归一，旧档加载自愈）。引擎侧零改动。
54. **1.5.44**（2026-11-21）：修 1.5.43 遗留的「金件列表依旧点不中」（m10689）—— 组行把字符串指针当 ImGui id（`PushID(group.plugin.c_str())`，而 `Golden::Groups()` 每帧返回新副本），按下帧与松开帧的 id 不同，点击被 ImGui 丢弃。改用行号 id，选中日志升到 info 并带位置。1.5.43 的显式宽高 / 手动导出 / light id 宽度全部保留。
55. **1.5.45** 金件单件添加改成「选 ESP → 点该 ESP 的装备」（两处入口共用同一列表，无手输 FormID）；从 ESP 生成套装按服装名最长共享前缀分组，组内仍按槽位冲突拆变体；单服装 ESP 命名与以前一致。


## 常见问题

**施放 “Change Outfit” 法术没反应？** 先确认 Scripts 目录里有 SkyrimOutfitSystemNativeFuncs.pex（1.0.1 及更早漏了它，见 docs/CHANGELOG.md）。缺这个文件时 Papyrus.0.log 会出现 “Cannot open store for class “SkyrimOutfitSystemNativeFuncs””。另外快速选择窗口需要 SKSE Menu Framework；没装时法术会弹 HUD 提示而不是静默失败。

**施放 “Change Outfit” 直接随机换装，我想要列表？** 1.0.3 起默认就是列表（快速选择窗口）。若你的 ini 里还有旧行为，检查 `[RandomOutfit] QuickSlotRandom`：off = 弹窗，on = 随机；也可以在菜单 Settings → Random outfit 里改。菜单里找不到设置项的话，说明 DLL 还是旧版（Settings 页应有 Hotkeys 与 Random outfit 两段）。

**NPC / 其它 mod 还是看不穿我的幻化？** 1.1.0 起不再重绑 Papyrus 的 `Actor.GetWornForm` / `WornHasKeyword`（感知功能已移除），改为针对具体 mod 的数据级兼容：

- **Advanced Nudity Detection**：写它的裸体/上身/下身三个阵营。装好后日志应有一行 `Compatibility: Advanced Nudity Detection 4.2.0.0 detected; nudity, topless and bottomless ranks now follow the displayed outfit.`，AND 自己的状态显示与依赖它的对话条件随之变化。若阵营 EditorID 被改，日志会变成 `its nudity factions are missing`。
- **Procedural Armor Damage**：靠真实护甲被发现，幻化件本身撕不到（它不在背包里）。开 `ExtraLogging` 后 `PAD compatibility:` 行会指出“有幻化但下面没有真实护甲”的槽位。
- **引擎内部的 TESCondition**（原版 NPC 台词、守卫盘问这类）读的是真实装备的 `ExtraWorn` 标记，条件函数表地址不在 Address Library 里，插件无法安全改写——幻化成空套装时引擎仍认为你穿着衣服。这是外观替换技术的边界（衣服没真脱），只能靠具体 mod 自己的接口绕过。
- 直接调 `Actor.GetWornArmor` / `GetInventory` 的 DLL 插件同样看不到幻化（CommonLibSSE-NG 里这些是内联实现，没有可挂钩的入口）。

**翻译文件放哪、怎么加一种语言？** `Data\interface\translations\` 下，文件名必须是 `SkyrimOutfitSystemNG_<language>.txt`（`<language>` 就是语言下拉里显示的名字，如 `english`、`chinese`、`german`）。复制 `_english.txt` 改名为 `_german.txt`、把 TAB 右边改成德语，重启游戏即可在下拉里看到 German；不需要改 ini、不需要编译。文件必须存成 UTF-16LE 带 BOM 或 UTF-8，行格式 `$English source text<TAB>译文`。

**快速选择窗口标题写着 “Debug”，而且位置/大小记不住？** 1.4.1 及更早的版本用 `igGetCurrentWindow() != nullptr` 判断“框架已开窗”，但 ImGui 每帧都会隐式 `Begin("Debug##Default")`，这个判断恒为真 —— 于是内容全画进那个隐式窗口（标题就是 Debug），`[UI] QuickPickerX/Y/Width/Height` 也从未被应用。1.4.2 改为由快速选择窗口自己 `Begin/End`，并用 `ImGuiCond_Always` 套用 ini 里的矩形：现在拖动/缩放后关闭会记住，重启游戏也保持；直接改 ini 的数字同样生效。日志会打印 `Quick picker: opening at x,y with wxh (restored from the ini|centred).`

**导入 OutfitSystemData.json 后策略变成“从不显示任何东西”？** 1.4.1 及更早只认四字符码；如果你的文件里写的是本地化标签（如“需要已装备（槽位有装备时才显示套装）”），认不出的值会让该槽位什么都不显示。1.4.2 的 `NormalizePolicyCode()` 同时接受四字符码、翻译键、英文标签与新旧中文标签。**导出格式**：1.4.3 起写数字枚举（与原版 `OutfitSystemData.json` 一致），1.4.1/1.4.2 曾写成四字符码字符串。若仍是旧 DLL，请升级后再导入。

**老存档里的槽位策略变成「始终使用套装」了？** 这是 1.4.0 及更早版本的迁移 bug（v4 co-save 的槽位策略是数字枚举，之前没解析，全部落回默认 `XXOO`）。1.4.1 已按原版 `Policy::from_int` 映射还原（0=XXXX、1=XXXE、2=XXXO、3=XXOX、4=XXOE、5=XXOO、6=XEXX、7=XEXE、8=XEXO、9=XEOX、10=XEOE、11=XEOO，≥128 为 `CustomPolicyNNN`）。已用旧版本迁移过一次的存档，重新导入旧 co-save（或用原版 `OutfitSystemData.json` 导入）即可恢复。

**菜单是英文的，能切中文吗？** 能：Settings → Language 选「中文」（或 ini `[UI] Language = zh`）。前提是菜单框架本身能画中文——`Data/SKSE/Plugins/SKSEMenuFramework.ini` 里 `[Fonts] EnableChinese = true`，并且它指定的字体（默认 `CN.ttf`）真的在 `Data/SKSE/Plugins/Fonts/` 里。不满足时插件会保持英文并在日志写明缺什么（`Language: Chinese was requested but the menu framework has no CJK font loaded`），不会画出一屏方块。

**PAD 菜单里的 “Tracked armors” 是空的 / 挨打幻化衣服没变化？** “Tracked armors” 只列已经产生过损伤记录的护甲副本，空列表 = 还没撕过任何东西。真正决定能不能撕的是「这个槽位底下有没有真实护甲」：幻化件只在背包里不存在，PAD 必须有一个真实护甲条目来存损伤。点 Settings → Mod compatibility → **Log slot report**，日志里每个槽位会写成 `shown 'X' | real 'Y'`；出现 `real '<none>'` 的槽位就是 PAD 摸不到的地方（例如只幻化了一件衣服、身上没穿任何真实胸甲）。先在那些槽位穿上真实护甲，PAD 就会正常撕。

## 已知限制

- 本机没有安装 Skyrim，所有游戏内行为**没有实机验证**；静态验证项见 docs/DELIVERY.md。
- 旧 co-save（原版 protobuf 记录，版本 4/5/6）会在读档时自动迁移为 JSON（版本 7）；版本 3 及更早不支持。
- RemoveActor 拒绝移除玩家。
- VR 未构建。

## 许可

沿用原项目 CC BY-NC-SA 4.0，见 LICENSE.md。
