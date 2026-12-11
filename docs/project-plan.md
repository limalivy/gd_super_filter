# Grim Dawn Super Filter（GDSF）项目规划文档（早期阶段一归档）

> **文档状态**：本文为项目启动初期的阶段一设计规划稿（其中部分早期方案如 `.json` 规则、`.sfbin` v1、C# 编译器与 `providers/*.provider.json` 均已演进替换）。**当前已落地的 v3 正式架构与接口请以 [`architecture.md`](architecture.md) 和 [`gdsf_language_spec.md`](gdsf_language_spec.md) 为准。**
> 目标游戏版本：**Grim Dawn v1.3.1.2 (x64)**（含 AoM / FG / FoA `GDX3`，Steam Build `26655545`）
> 技术依据：[逆向分析报告](reverse-engineering.md)，核心工程与运行安全经验借鉴 [GDIB](https://github.com/limalivy/gdia)。

---

## 1. 项目愿景与核心目标

打造一套面向 Grim Dawn 的**可扩展战利品超级过滤系统（GDSF）**，兼顾极致易用性、100% 跨语言稳定性、毫秒级运行性能以及开放的第三方工具联动能力：

1. **原版面板无缝融合**：在游戏原版「战利品过滤器」面板内增加 **「超级过滤」** 勾选框与方案选择器，开启后立即接管/增强过滤，关闭后无缝回退原版过滤器，**不修改原生 `player.gdc` 存档**。
2. **原生桌面端 + 内嵌 WebView2 积木编辑器**：桌面配置端采用**原生 .NET 9 WPF 应用**（无独立 Web 服务、无 React/Vue 前端工程、无 Electron），仅在规则画布区域内嵌轻量 `WebView2` 加载本地静态 **Blockly**，让玩家像搭积木一样编写任意嵌套逻辑规则。
3. **编译型字节码 + 游戏内无循环解释器**：规则由 Blockly 生成规范 JSON 源码，经桌面端**自定义编译器**完成语法/类型检查与短路优化，编译为紧凑二进制字节码（`.sfbin`）；游戏内 C++17 DLL 集成轻量级**非图灵完备栈式虚拟机（无循环、无自定义函数、仅严格前向跳转）**解释执行，天然防死循环、零堆分配、纳秒~微秒级耗时。
4. **100% 跨语言通用**：底层规则与字节码只存 DBR 记录路径、品质枚举与结构化属性枚举 ID；运行时直接调用游戏 `Accumulator` 数值接口判定，**彻底无视游戏语言（中/英/日/俄等）、第三方汉化与彩色补丁（Rainbow Filter）**。
5. **开放式外部函数透传（External Provider 机制）**：支持任意外部工具（例如未来的 GDIB 装备库、或其他社区插件）向 GDSF 注册自定义只读查询函数，自动生成对应的 Blockly 积木并在游戏内实时联动（例如判断“某紫装在外部仓库中的数量 > 5”）；**首期暂不直接改动或耦合 GDIB，但完整设计与验证该开放协议**。
6. **全链路视觉强化 & 与 GDIB 和平共存**：支持自定义显隐、光柱样式、右上角小地图星标、掉落音效与地上已掉落装备实时热更新；采用 `x64/dinput8.dll` 代理，与 GDIB（`x64/winmm.dll`）同进程零冲突共存。

---

## 2. 系统总体架构

```mermaid
flowchart LR
    subgraph DESKTOP["原生桌面程序 (GDSuperFilter.App / .NET 9 WPF)"]
        WPF["原生 WPF UI<br/>规则列表 / 装备词缀搜索弹窗 / 模拟器 / 安装诊断"]
        WV["内嵌 WebView2 (纯本地静态资源)<br/>Blockly 积木画布 + 动态扩展积木"]
        INDEX["ARZ/ARC 离线词典索引器 (C#)"]
        COMP["自定义规则编译器 (C#)<br/>类型检查 / 短路优化 / Hash池化 → .sfbin"]
        WPF <-->|"进程内 PostWebMessage"| WV
        INDEX --> WPF
        INDEX --> COMP
        WV -->|"Blockly JSON AST"| COMP
    end

    subgraph STORAGE["%LOCALAPPDATA%\\GDSuperFilter\\"]
        SRC["profiles/*.json (源码 / 社区分享)"]
        BIN["profiles/*.sfbin (二进制字节码)"]
        STATE["state.json (总开关 & 当前方案)"]
        PROV_DIR["providers/*.provider.json (第三方函数清单)"]
    end

    subgraph GAME["Grim Dawn x64 进程"]
        PROXY["x64/dinput8.dll 代理 (6导出转发)"]
        DLL["GDSuperFilter.dll (C++17 / MinGW-w64)"]
        VM["字节码校验器 + 无循环栈式 VM<br/>(支持 CALL_EXT + 评估缓存)"]
        EXT_REG["外部函数注册表 (Push 注册 / Pull 探测)"]
        HOOKS["Game.dll / Engine.dll Hooks<br/>PassLootFilter / Beam / Minimap / RenderRect"]
        OVERLAY["D3D11 Present Overlay (原版面板内嵌开关)"]
        EXT_TOOL["任意外部工具 DLL<br/>(如未来 GDIB / 社区插件)"]

        PROXY --> DLL
        DLL --> VM
        DLL --> EXT_REG
        DLL --> HOOKS
        DLL --> OVERLAY
        VM <-->|"CALL_EXT (O(1) 透传)"| EXT_REG
        EXT_TOOL -.->|"主动注册或导出发现"| EXT_REG
    end

    PROV_DIR -->|"扫描生成 Blockly 积木 & 编译校验"| WPF
    PROV_DIR --> COMP
    COMP -->|"原子写"| SRC
    COMP -->|"原子写"| BIN
    BIN -.->|"mtime 热重载"| VM
    STATE <-->|"双向同步开关"| OVERLAY
```

### 技术栈选型

| 组件 | 选型 | 理由 |
| --- | --- | --- |
| **原生桌面 GUI** | **C# / .NET 9 WPF + `Microsoft.Web.WebView2`** | 本机已安装 `.NET 9.0.302 SDK`；90% 界面为原生 WPF（虚拟化大列表、原生搜索框、高 DPI、中文输入零痛点），仅积木画布使用系统自带 WebView2 加载本地静态 `blockly_compressed.js`，无需 Node 运行时、无需 Web 服务器、无需前端构建框架 |
| **ARZ/ARC 索引器 & 规则编译器** | **C#（集成在桌面端同一工程）** | 共享同一套规范枚举与模型；桌面端内置规则模拟器可直接运行同构 VM 验证编译产物 |
| **游戏内运行库** | **C++17 + MinGW-w64 x64 + MinHook 1.3.3 + D3D11/ImGui** | 与 GDIB 成熟工程体系一致，零外部运行时依赖；纯静态链接的无循环字节码 VM 仅 ~400 行 C++17 |
| **代理加载器** | **x64 `dinput8.dll` 代理** | 由游戏 `DirectInput.dll` 启动即加载，不在 `KnownDLLs` 中，仅需转发系统 `dinput8.dll` 的 6 个导出，与 GDIB 使用的 `x64/winmm.dll` 正交天然共存 |
| **跨端协议单一事实源** | **`spec/vm_spec.json`** | 统一定义全部 Opcode、属性枚举 ID、内置函数与 `.sfbin` 版本号，驱动 C# 编译器与 C++ VM 黄金测试（Golden Tests） |

---

## 3. 原生桌面端与内嵌 WebView2（Blockly）交互设计

### 3.1 界面分层：避免“大画布灾难”
- **左侧（原生 WPF）**：方案下拉/新建/导入导出 + **规则列表**（每条规则独立一行，支持拖拽调整优先级、启用开关、分组标签、搜索过滤、复制删除）。
- **中部（内嵌 WebView2 · Blockly 画布）**：**一次只编辑当前选中的单条规则**（或嵌套逻辑块），画布清爽不卡顿；顶部提供快捷积木模板按钮（如“品质全显”“装备名+属性阈值”“扩展函数判断”）。
- **右侧（原生 WPF）**：动作面板（显隐、光柱样式预览、小地图星标预览、音效选择、命中后是否继续向下匹配 `stopOnMatch`）。
- **其他原生页签**：
  1. **规则模拟器**：任选数据库装备 + 词缀 + 模拟数值 + 模拟外部函数返回值，直接运行编译后的 `.sfbin` 查看逐条命中轨迹。
  2. **装备与词缀词典**：离线浏览基础库 + `gdx1~3` + `localization/*.zip` + Mod，右键一键加入规则。
  3. **扩展插件管理（Providers）**：展示本机已发现的外部工具清单（`providers/*.provider.json`）及其提供的函数列表与启用状态。
  4. **安装与诊断**：一键安装/卸载 `x64/version.dll` 代理、模块指纹检查、日志查看。

### 3.2 原生 WPF ↔ WebView2 桥接约定
WebView2 通过 `SetVirtualHostNameToFolderMapping("gdsf.local", localAssetsDir, ...)` 加载纯本地静态文件（`editor.html` + `blockly_compressed.js` + `zh-hans.js` + `en.js`），零网络请求、零外部 CDN：

| 方向 | 消息类型 | 用途 |
| --- | --- | --- |
| WPF → WebView2 | `init_catalog_and_providers` | 注入界面语言、全部结构化属性下拉项、所有已发现的 `Provider` 动态积木定义 |
| WPF → WebView2 | `load_rule_workspace` | 加载当前选中规则的 Blockly JSON 状态 |
| WebView2 → WPF | `open_item_picker` / `open_affix_picker` | 玩家点击积木上的装备/词缀槽 → 唤起**原生 WPF 模糊搜索弹窗**（解决数万条目下拉卡顿） |
| WPF → WebView2 | `picker_result` | 把用户选中的 `{ fieldToken, recordPath, displayName, colorHex }` 回填进指定积木 |
| WebView2 → WPF | `workspace_changed` | 回传 Blockly JSON 与提取后的语义 AST，触发 C# 实时语法检查与 `.sfbin` 编译 |

---

## 4. 规则编译管线、二进制格式（`.sfbin`）与栈式 VM

### 4.1 语言能力边界（严格非图灵完备）
- **支持**：
  - 装备基础属性读取（品质、特绿/双绿/套装/飞升、装备/武器类型、物品/需求等级、基底/前后缀/套装记录集合匹配）
  - 装备结构化数值属性读取（角色属性、点伤、伤害%、抗性、护甲、格挡、反击、CDR、伤害转化）
  - 比较运算（`==`, `!=`, `>`, `>=`, `<`, `<=`）
  - 基础算术聚合（`+`, `-`, `min`, `max`，支持如“火抗 + 冰抗 + 电抗 > 90”）
  - 逻辑运算（`AND`, `OR`, `NOT`，编译为**短路前向跳转**）
  - 条件分支（`如果 ... 否则如果 ...`）与多条动作设置（显隐、光柱、小地图、音效、颜色、`HALT`）
  - **外部只读函数透传调用（`CALL_EXT`）**与提供方在线检测（`EXT_IS_READY`）
- **明确禁止**：`for / while` 循环、后向跳转、自定义函数与递归、任意内存读写。

### 4.2 `.sfbin` 二进制文件格式（v1）

所有多字节整数采用小端序（Little-Endian），按 4/8 字节对齐，支持 `mmap` 或一次性读入只读内存缓冲：

```text
+---------------------------------------------------------------+
| Header (64 Bytes)                                             |
|  magic[4] = "GDSF" | formatVer(u16)=1 | vmSpecVer(u16)=1      |
|  flags(u32)        | crc32(u32) (覆盖 Header 之后的全部字节)    |
|  fallbackMode(u8)  | maxStackDepth(u8)| reserved(u16)         |
|  ruleCount(u32)    | requiredCapsMask(u64) (静态能力需求位图)   |
|  stringPoolOff/Sz  | recordSetOff/Sz  | extImportOff/Sz       |
|  bytecodeOff/Sz    | debugInfoOff/Sz                          |
+---------------------------------------------------------------+
| StringPoolSection                                             |
|  去重后的 UTF-8 规范小写字符串（DBR 路径、providerId、fnName）  |
+---------------------------------------------------------------+
| RecordSetSection                                              |
|  每组记录集合 = { count(u32), sorted uint64_t hashes[],        |
|                   uint32_t strOffsets[] }                     |
|  运行时对当前装备 DBR 算 FNV-1a 64-bit 哈希，二分查找 + 串核对  |
+---------------------------------------------------------------+
| ExtImportSection (借鉴 PE/WASM Import Table)                   |
|  条目[slot] = { providerIdStrOff, fnNameStrOff,               |
|                 retType(u8), argc(u8), argTypes[8] }          |
+---------------------------------------------------------------+
| BytecodeSection                                               |
|  定长/紧凑指令流，所有跳转均为 u16 相对正偏移（严格向前跳）     |
+---------------------------------------------------------------+
| DebugInfoSection (可选)                                       |
|  pc → ruleIndex / ruleId 映射，供日志与模拟器高亮命中规则       |
+---------------------------------------------------------------+
```

### 4.3 核心指令集（Opcode 清单，共 ~29 条）

栈槽类型采用紧凑标记值 `struct VmVal { ValTag tag; union { int32_t i; float f; uint8_t b; uint32_t strOff; }; }`，其中 `ValTag` 包含 **`Bool`、`Int32`、`Float32`、`StrRef`、`Unknown`（外部函数不可用时的保守空值）**。

| 分类 | 指令 | 操作数 | 语义说明 |
| --- | --- | --- | --- |
| **常量入栈** | `PUSH_BOOL` / `PUSH_I32` / `PUSH_F32` / `PUSH_STR` | `u8` / `i32` / `f32` / `u32` | 压入字面量或字符串池偏移 |
| **基础元数据** | `LOAD_CLASS` / `LOAD_DROP_CLASS` | 无 | 压入 `ItemClassification`（0..15 / 含双绿 16..17） |
| | `LOAD_ITEM_TYPE` / `LOAD_WEAPON_TYPE` | 无 | 压入装备/武器类型枚举 |
| | `LOAD_ITEM_LEVEL` / `LOAD_REQ_LEVEL` | 无 | 压入物品等级 / 需求等级 |
| | `HAS_FLAG` | `u8 flagId` | 压入 bool（`MI / DoubleRare / MIDoubleRare / Set / Ascended / PetBonus / MyMastery / OtherMastery / 2HMelee / Retaliation`） |
| **DBR 集合匹配** | `MATCH_RECORD_SET` | `u8 kind, u16 setIdx` | `kind`: `base / prefix / suffix / set / ascendant`；惰性取 `ItemReplicaInfo` 并二分哈希匹配 |
| **结构化属性** | `LOAD_CHAR_STAT` | `u8 attrType, u8 mode` | 惰性初始化 `CharAttributeAccumulator`，取 `Val(0)/Mod(1)/Mult(2)` 压入 `f32` |
| | `LOAD_COMBAT_STAT` | `u8 domain, u8 type, u8 dmgType` | 惰性初始化对应 `CombatAttributeAccumulator`，取伤害%/点伤/抗性/护甲/反击压入 `f32` |
| | `LOAD_SKILL_STAT` | `u8 type, u8 isMod` | 惰性初始化 `SkillAttributeAccumulator`（CDR/耗蓝等）压入 `f32` |
| | `LOAD_SHIELD_STAT` | `u8 field` | 盾牌格挡率/格挡值/吸收/恢复压入 `f32` |
| **算术与比较** | `ADD_F` / `SUB_F` / `MIN_F` / `MAX_F` | 无 | 浮点组合运算（任一操作数为 `Unknown` 则传播为 `Unknown`） |
| | `CMP_EQ / NE / GT / GE / LT / LE` | 无 | 数值/布尔比较（`Int32` 自动提升 `Float32`；**任一侧为 `Unknown` 则一律返回 `false`**） |
| **逻辑与流控** | `NOT` | 无 | 逻辑取反（`Unknown` 取反仍保守视为 `false`） |
| | `POP` | 无 | 弹出栈顶（配合短路指令清理） |
| | `JMP_FWD` | `u16 rel` | `pc += rel`（严格前向） |
| | `JMP_IF_FALSE_PEEK` / `JMP_IF_TRUE_PEEK` | `u16 rel` | 短路实现 `AND` / `OR`（条件满足时不弹栈直接跳过右操作数） |
| | `JMP_IF_FALSE_POP` | `u16 rel` | 弹出布尔值，为 `false` 时跳过整条规则动作块 |
| **外部透传** | `EXT_IS_READY` | `u16 importSlot` | 检查指定外部函数所属 Provider 当前是否已绑定在线，压入 `bool` |
| | `CALL_EXT` | `u16 importSlot, u8 argc` | 弹出 `argc` 个参数，经外部函数表调用第三方只读函数并压入返回值（未绑定/失败压入 `Unknown`） |
| **动作与终止** | `SET_ACTION` | `u8 kind, u8 value` | 写入 `FilterDecision`（`visibility / beam / minimap / sound / color`） |
| | `HALT` | `u16 ruleIndex` | 结束求值并返回最终 `FilterDecision` |

### 4.4 加载期静态字节码校验器（Bytecode Verifier）
DLL 每次加载或热重载 `.sfbin` 时，先执行一次 `< 0.1ms` 的单遍静态校验：
1. 校验 `magic`、`formatVer`、`vmSpecVer` 与 `crc32`；
2. 校验全部段边界在文件尺寸内、字符串池以 `\0` 结尾、RecordSet 哈希单调有序；
3. 线性扫描指令流：所有 Opcode 合法、所有 `JMP_*` 的目标地址严格满足 **`target > pc && target < bytecodeSize`** 且落在合法指令边界；
4. 校验所有 `setIdx`、`importSlot`、枚举参数未越界，且抽象求值栈深全程 `0 <= sp <= 64`。
5. 校验失败时**拒绝切换**并输出详细错误日志，继续沿用上一份有效规则或回退原版过滤器。

---

## 5. 开放式外部工具注册、联动与 Blockly 自动集成协议（`GDSF Ext API v1`）

> **设计原则**：首期不直接修改或绑定 GDIB，但将外部函数能力抽象为**完全开放的标准协议**。任何第三方工具（包括未来接入的 GDIB、自定义仓库统计、角色构筑评分器等）只要遵循以下双契约，就能在**不修改 GDSF 源码**的前提下，实现「自动出现在 Blockly 工具箱 → 参与规则编译 → 游戏内实时联动执行」。

### 5.1 契约一：静态函数清单（`providers/<providerId>.provider.json`）

第三方工具在安装或首次启动时，向 `%LOCALAPPDATA%\GDSuperFilter\providers\` 写入一份标准 JSON 清单文件（以未来 GDIB 接入为例）：

```json
{
  "schemaVersion": 1,
  "providerId": "gdib",
  "version": "1.0.0",
  "displayName": {
    "zh": "GDIB 装备库",
    "en": "GDIB Item Box"
  },
  "runtime": {
    "mode": "pull_or_push",
    "moduleName": "GDIB.dll",
    "exportSymbol": "gdsf_provider_v1"
  },
  "functions": [
    {
      "name": "count_current_item",
      "returnType": "int",
      "params": [
        {
          "name": "mode",
          "type": "enum",
          "default": -1,
          "options": [
            { "value": -1, "label": { "zh": "当前模式", "en": "Current" } },
            { "value": 0,  "label": { "zh": "普通", "en": "Softcore" } },
            { "value": 1,  "label": { "zh": "专家", "en": "Hardcore" } },
            { "value": 2,  "label": { "zh": "全部", "en": "All" } }
          ]
        }
      ],
      "blockly": {
        "category": { "zh": "扩展 · GDIB 装备库", "en": "Ext · GDIB" },
        "color": 210,
        "message": {
          "zh": "GDIB 中当前装备的数量 (模式: %1)",
          "en": "GDIB count of current item (mode: %1)"
        },
        "tooltip": {
          "zh": "查询当前掉落装备在 GDIB 装备库中的已有数量；GDIB 未运行时返回未知。",
          "en": "Returns the count of this item's base record in GDIB."
        }
      }
    },
    {
      "name": "count_record",
      "returnType": "int",
      "params": [
        {
          "name": "baseRecord",
          "type": "item_record",
          "label": { "zh": "指定装备", "en": "Item" }
        },
        {
          "name": "mode",
          "type": "enum",
          "default": -1,
          "options": [
            { "value": -1, "label": { "zh": "当前模式", "en": "Current" } },
            { "value": 0,  "label": { "zh": "普通", "en": "Softcore" } },
            { "value": 1,  "label": { "zh": "专家", "en": "Hardcore" } }
          ]
        }
      ],
      "blockly": {
        "category": { "zh": "扩展 · GDIB 装备库", "en": "Ext · GDIB" },
        "color": 210,
        "message": {
          "zh": "GDIB 中 %1 的数量 (模式: %2)",
          "en": "GDIB count of %1 (mode: %2)"
        }
      }
    }
  ]
}
```

### 5.2 如何与 Blockly 联动（全自动动态积木生成）

1. **自动扫描与热发现**：桌面端 WPF 启动时（及通过 `FileSystemWatcher` 监听）扫描 `%LOCALAPPDATA%\GDSuperFilter\providers\*.provider.json`。
2. **动态生成积木与工具箱分类**：WPF 把合法清单发给 WebView2；`editor.html` 自动遍历每个 `provider.functions[]`：
   - 注册积木类型 `ext::<providerId>::<fnName>`；
   - 根据 `returnType` 自动设定 Blockly 输出连接类型（`int/float → Number`、`bool → Boolean`、`string → String`）；
   - 根据每个 `param.type` 自动绑定控件：
     - `enum` → `FieldDropdown`
     - `item_record` / `affix_record` → 复用**原生 WPF 模糊搜索弹窗**自定义 Field
     - `int` / `float` / `bool` / `string` → Blockly 值输入插槽（可填常量也可嵌套其他表达式积木）
   - 自动同时为每个 Provider 生成一块内置检测积木：`[扩展 <displayName> 已就绪]`（编译为 `EXT_IS_READY`）。
3. **跨机分享与缺失扩展容错**：
   - 当玩家导入的 `.json` 规则引用了本机未安装的 Provider 时，桌面端依据规则内保留的签名元信息自动渲染为灰色的**“缺失扩展占位积木”**（不报错、不丢数据，允许继续编辑其他规则）；编译时仍正常写入 `ExtImportSection`，游戏内运行时该槽位保持 `UNBOUND`，安全降级为 `Unknown`。

### 5.3 契约二：运行时同进程纯 C ABI（双向发现，解耦加载顺序）

为了让任意外部工具 DLL 都能与 `GDSuperFilter.dll` 稳定联动且**不受 DLL 加载先后顺序影响**，同时支持 **Push（主动注册）** 与 **Pull（被动探测）** 两种模式：

- **Push 模式（外部工具主动注册，推荐）**：
  `GDSuperFilter.dll` 公开导出两个纯 C 函数：
  ```c
  // 返回 0 成功；外部 DLL 随时可调用（哪怕比 GDSF 晚加载）
  int32_t gdsf_register_provider_v1(const GdsfProviderV1* provider);
  void    gdsf_unregister_provider_v1(const char* providerId);
  ```
- **Pull 模式（GDSF 主动探测已加载模块）**：
  `GDSuperFilter.dll` 读取 `.sfbin` 的 `ExtImportSection`（及对应 `.provider.json` 的 `runtime.moduleName` / `exportSymbol`），在游戏主线程中定期/按需调用 `GetModuleHandleW(moduleName)` + `GetProcAddress(exportSymbol)` 拉取 `const GdsfProviderV1*`（解决外部工具比 GDSF 早加载的问题）。

#### 标准 C ABI 结构体定义（`include/gdsf_ext_abi.h`，零 C++ ABI 依赖）

```c
#pragma once
#include <stdint.h>

#define GDSF_EXT_ABI_VERSION 1

typedef enum GdsfExtValType {
    GDSF_VAL_UNKNOWN = 0,
    GDSF_VAL_BOOL    = 1,
    GDSF_VAL_INT32   = 2,
    GDSF_VAL_FLOAT32 = 3,
    GDSF_VAL_STRING  = 4   // 只读 UTF-8 const char*，调用期间有效
} GdsfExtValType;

typedef struct GdsfExtValue {
    uint32_t type;         // GdsfExtValType
    uint32_t reserved;
    union {
        int32_t     i32;
        float       f32;
        uint8_t     b;
        const char* str;
    };
} GdsfExtValue;

// GDSF 传给外部函数的当前物品只读视图（外部工具无需逆向 GAME::Item 内存偏移）
typedef struct GdsfItemViewV1 {
    uint32_t    structSize;
    uint32_t    objectId;
    int32_t     classification;      // ItemClassification (0..15)
    int32_t     dropClassification;  // 含 DoubleRare(16) / MIDoubleRare(17)
    int32_t     itemLevel;
    int32_t     reqLevel;
    uint8_t     isHardcore;          // 当前角色是否专家模式
    uint8_t     isMI;
    uint8_t     isSet;
    uint8_t     isAscended;
    const char* baseRecord;          // 规范小写 DBR 路径（按需填充）
    const char* prefixRecord;
    const char* suffixRecord;
    const char* setRecord;
    const char* modName;
} GdsfItemViewV1;

typedef enum GdsfExtStatus {
    GDSF_EXT_OK          = 0,
    GDSF_EXT_UNAVAILABLE = 1,  // 工具未就绪/数据加载中 → VM 转为 Unknown
    GDSF_EXT_ERROR       = -1  // 参数错误或内部失败 → 计入熔断计数并转为 Unknown
} GdsfExtStatus;

typedef int32_t (*GdsfExtFn)(
    const GdsfItemViewV1* item,
    const GdsfExtValue*   args,
    uint32_t              argc,
    GdsfExtValue*         outResult,
    void*                 userData);

typedef struct GdsfExtFnDescV1 {
    const char* name;          // 与 provider.json 中 functions[].name 一致
    uint32_t    returnType;    // GdsfExtValType
    uint32_t    argc;
    uint32_t    argTypes[8];
    GdsfExtFn   fn;
    void*       userData;
} GdsfExtFnDescV1;

typedef struct GdsfProviderV1 {
    uint32_t structSize;
    uint32_t abiVersion;       // 必须为 GDSF_EXT_ABI_VERSION
    const char* providerId;    // 如 "gdib"
    // O(1) 状态版本号：外部工具库存/状态变动时递增，驱动 GDSF 实时失效缓存！
    uint64_t (*getStateVersion)(void* userData);
    uint32_t functionCount;
    const GdsfExtFnDescV1* functions;
    void* userData;
} GdsfProviderV1;
```

### 5.4 联动保障机制（缓存失效、保守降级与熔断）
1. **实时状态联动**：`GDSuperFilter` 缓存键为 `(objectId, ruleVersion, extStateHash)`。每帧在 `GameEngine::Update` 中汇总所有已绑定 Provider 的 `getStateVersion()`（仅几次指针调用，< 20 纳秒）；一旦任一外部工具状态变化（如未来 GDIB 刚入库第 5 件某紫装），`extStateHash` 立刻更新，地上第 6 件同类紫装的光柱/显隐/小地图图标**下一帧立即响应**。
2. **保守降级语义**：未安装/未绑定/返回 `GDSF_EXT_UNAVAILABLE` 时，VM 栈压入 `Unknown`，所有数值比较（如 `数量 > 5`）一律求值为 `false`，绝不误隐藏装备；高级用户也可配合 `EXT_IS_READY` 写明确兜底分支。
3. **故障熔断保护**：单次外部调用禁止跨 DLL 抛 C++ 异常；若某 Provider 连续返回错误或触发保护计数阈值，自动熔断卸载该 Provider 并记日志，确保主游戏零崩溃。

---

## 6. 游戏内 DLL（`GDSuperFilter.dll`）模块与面板集成设计

### 6.1 模块分层
```text
native/src/
├── proxy/                  # x64 dinput8.dll 代理（转发 6 个导出，与 GDIB winmm.dll 共存）
├── game/
│   ├── version.h           # 模块指纹（与 game-version.json 校验）
│   ├── abi.h               # MsvcString / Replica / Rect / 四大 Accumulator 布局校验
│   ├── symbols.h / .cpp    # kSymbols 导出符号表（禁止非零硬编码 RVA）
│   ├── item_inspector.cpp  # 惰性提取 Item 数据与 Accumulator 数值，构造 GdsfItemViewV1
│   ├── beam_manager.cpp    # 安全创建/热替换/销毁 Item+0xB78 光柱 EffectEntity
│   └── hooks.cpp           # PassLootFilter / Beam / Minimap / DropSound / RenderRect Hooks
├── vm/                     # 零 Windows/游戏头依赖，100% 离线可测
│   ├── sfbin_format.h      # .sfbin 二进制格式常量与头部结构
│   ├── verifier.cpp        # 加载期 CRC32 + 边界 + 前向跳转 + 栈深静态校验器
│   ├── vm.cpp              # 无循环栈式字节码解释器（~400 行 C++17）
│   ├── ext_registry.cpp    # 外部 Provider 注册表（Push/Pull 绑定、版本汇总、熔断）
│   └── eval_cache.h        # (objectId, ruleVersion, extStateHash) LRU 缓存
├── ui/
│   ├── d3d11_overlay.cpp   # DXGI Present/Present1/ResizeBuffers 安全 Hook（借鉴 GDIB）
│   ├── filter_panel_ui.cpp # 追踪原版过滤面板背景矩形，底部内嵌「超级过滤」开关与方案选择
│   └── input_hook.cpp      # 仅命中内嵌控件矩形时拦截点击，其余 100% 透传游戏
└── app/
    ├── main.cpp            # 15 秒延迟初始化 + 预检
    ├── frame_loop.cpp      # GameEngine::Update 驱动 .sfbin 热重载、Provider 探测与版本轮询
    └── logger.cpp          # 日志：%TEMP%\gdsf_proxy.log 与 %TEMP%\gdsf.log
```

### 6.2 原版战利品过滤器面板内嵌 UI
- 获取 `ui/lootfilter/lootfilter_windowbackgroundimage.tex` 对应的 `RenderTexture*`，Hook `Engine.dll` 的 `GraphicsCanvas::RenderRect` / `RenderStyledRect` 帧级追踪面板是否打开及缩放后的真实像素矩形 `dstRect`。
- 在原版面板底部「恢复默认」按钮（逻辑坐标 `(420, 567)`）右侧空白区嵌入：
  1. **「超级过滤」复选框**（复用原版 `buttoncheckbox*.tex` 贴图，视觉与原版一致）
  2. **当前方案快捷下拉框**（列出 `%LOCALAPPDATA%\GDSuperFilter\profiles\*.sfbin`）
  3. **扩展状态微标**（悬停显示已加载规则数及已连接的外部 Provider 列表）

---

## 7. 仓库目录结构规划

```text
gd_super_filter/
├── game-version.json             # 目标版本与 Game.dll / Engine.dll 模块指纹
├── build.ps1                     # 一键编译原生 DLL + 离线单测 + WPF 桌面端
├── spec/
│   ├── vm_spec.json              # Opcode / 枚举 / .sfbin 版本单一事实源
│   └── gdsf_ext_abi.h            # 对外公开的第三方工具接入纯 C ABI 头文件
├── docs/
│   ├── reverse-engineering.md    # 完整逆向报告
│   └── project-plan.md           # 本文档
├── native/                       # C++17 代理 + GDSuperFilter.dll
├── tests/                        # C++ 离线单测（Verifier / VM / ExtRegistry / Golden .sfbin）
├── app/                          # .NET 9 WPF 桌面配置程序（内嵌 WebView2 + Blockly）
│   └── GDSuperFilter.App/
│       ├── Assets/blockly/       # 本地静态 blockly_compressed.js + zh-hans.js + editor.html
│       ├── Services/             # ArzReader, ArcReader, CatalogBuilder, ProviderScanner, RuleCompiler, InstallerService
│       ├── Models/
│       ├── ViewModels/
│       └── Views/
├── presets/                      # 内置规则模板 JSON 与示例 Mock Provider 清单
└── tools/
    ├── verify-game-abi.ps1       # 离线 + 实机导出符号与结构体偏移自动体检
    └── install-proxy.ps1         # x64 dinput8.dll 校验安装 / 卸载脚本
```

---

## 8. 安全约束与自动化验证体系

### 8.1 运行安全红线
- 普通用户权限运行，**不修改 `Grim Dawn.exe`**，不触碰 Steam 配置与原版 `player.gdc` 存档格式。
- 所有游戏函数一律经 `GetProcAddress` 解析 MSVC 修饰名，禁止非零硬编码 RVA；模块指纹不符时静默降级停用。
- 保留 15 秒延迟初始化、D3D11 后缓冲身份检查、`ResizeBuffers` 清理、设备丢失停用逻辑。
- 光柱 `EffectEntity` 统一交由 `Engine.dll` `ObjectManager::DestroyObjectEx` 延迟回收。
- 第三方 Provider 严禁跨 DLL 抛异常，且受 `Verifier`、`Unknown` 保守降级和错误熔断三重保护。

### 8.2 测试验证矩阵
1. **跨端黄金测试（Golden Tests）**：C# 编译器把典型 Blockly JSON 规则（含嵌套 `AND/OR/NOT`、算术和、`CALL_EXT`）编译为 `.sfbin`，直接交给 C++ `Verifier + VM` 单测执行，验证结果 100% 一致；同时构造畸形/后向跳转/越界 `.sfbin` 验证 Verifier 100% 拦截。
2. **Mock Provider 端到端测试（不依赖 GDIB）**：在测试中编写一个极小的 `mock_provider.provider.json` + 内存模拟 Provider（模拟返回装备计数 `0 / 5 / 6` 与递增 `stateVersion`），完整验证：**清单发现 → Blockly 自动生成积木 → 编译 `ExtImportSection` → VM `CALL_EXT` 执行 → 版本变动缓存失效 → Provider 缺失时保守降级为 `Unknown`**。
3. **ABI 自动体检**：`verify-game-abi.ps1 -RequireGame` 校验 `Game.dll`、`Engine.dll` 全部导出与虚表槽位。
4. **实机回归清单**：验证与 GDIB 共存、切分辨率/UI 缩放/全屏、中英文切换规则一致、地上光柱热更新、面板内嵌开关交互。

---

## 9. 分阶段开发里程碑（M0 ~ M6）

| 阶段 | 核心交付物 | 验收标准 |
| --- | --- | --- |
| **M0：规范与原生骨架** | `spec/vm_spec.json`、`spec/gdsf_ext_abi.h`、`game-version.json`、`version.dll` 代理 + `GDSuperFilter.dll` 预检壳、`verify-game-abi.ps1` | 代理和 DLL 编译通过，实机体检全绿，进游戏 15 秒后日志正常且与 GDIB 共存无冲突 |
| **M1：字节码 Verifier + 栈式 VM + ExtRegistry** | `native/src/vm/` 完整实现（含 `CALL_EXT`、`EXT_IS_READY`、`Unknown` 传播、Push/Pull 外部注册表与 Mock Provider 离线单测） | 全部离线单测通过：畸形字节码 100% 拦截、短路求值、Mock 外部函数动态绑定与版本失效通过 |
| **M2：游戏核心 Hooks 与光柱/小地图接管** | `ItemInspector`（含全部 `Accumulator`）、`BeamManager`、`PassLootFilter` / `CreateBeamLoop` / `CreateBeamEnd` / `ToggleLootBeam` / `AppendDetailMapData` / `PlayDropSoundWorld` Hooks | 手工编译 `.sfbin` 实机验证：品质/指定装备/属性阈值过滤、自定义光柱、小地图星标、中英文切换一致 |
| **M3：原版过滤器面板内嵌 UI 与热重载** | Hook `GraphicsCanvas::RenderRect` / `RenderStyledRect`；D3D11 Overlay 在原版过滤面板底部内嵌「超级过滤」开关与方案选择；`.sfbin` 热重载与地上光柱实时更新 | 开关精准跟随原版面板与 UI 缩放；替换 `.sfbin` 后 1 秒内地上装备显隐与光柱实时变化 |
| **M4：WPF 桌面端 — 词典、Provider 扫描与规则编译器** | `.NET 9 WPF` 主壳；`ArzReader` / `ArcReader` / `CatalogBuilder`；`ProviderScanner`；`RuleCompiler`（JSON → `.sfbin`）与 C#/C++ 跨端黄金测试；一键安装诊断页 | 全游戏装备/词缀秒级索引搜索；C# 编译产物 100% 通过 C++ VM 黄金测试 |
| **M5：内嵌 WebView2 Blockly 编辑器与动态扩展积木** | 本地静态 Blockly 画布 + WPF 双向桥接；原生 WPF 装备/词缀搜索弹窗联动；根据 `providers/*.provider.json` 动态生成扩展积木与占位积木；桌面端规则模拟器 | 用积木零手写 JSON 配出嵌套属性阈值规则和 Mock 扩展函数规则，保存即编译热推游戏生效 |
| **M6：压测打磨与发布打包** | 同屏 200+ 掉落物性能压测、异常场景回归、第三方 Provider 接入指南文档、单包发布脚本 | 零已知崩溃与内存泄漏，具备开放接入 GDIB 及其他社区插件的完整条件 |
