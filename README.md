# Grim Dawn Super Filter (`GDSF`)

面向 **Grim Dawn v1.3.1.2 (x64)**（支持本体 + AoM / FG / FoA `GDX3`，Steam Build `26655545`）的**跨语言可视化超级装备过滤器**与规则引擎。

> **设计原则**：专注过滤**装备**（`ItemEquipment`），不修改 `Grim Dawn.exe`，不改动原版 `player.gdc` 存档，彻底无视客户端语言与彩虹补丁（Rainbow Filter）。

---

## 核心亮点

- **100% 跨语言、结构化属性过滤**
  - 不匹配装备显示文本，直接读取游戏原生 `DBR` 路径、品质/部位枚举、装备标记（特绿 / 双绿 / 套装 / 升华 / 当前职业专精等）与 `Accumulator` 实证数值表；
  - 完整覆盖 **494 项实证属性**：全抗性与抗性上限、OA/DA、护甲/格挡、三速/CDR、DoT 持续时间加成与缩短、种族歧视伤害、宠物全套属性、伤害转化、以及 `+全技能 / +专精 / +单技能 / 技能修饰`；
  - 词缀支持按 ARZ 原生 `ItemNameTag` 自动合并（同类词缀不同等级/词条一键合并选择）。

- **精准过滤器（O(1) 直达）+ 通用多分支过滤器**
  - **精准过滤器 (`precision`)**：绑定唯一底材，运行时哈希表 O(1) 命中直达，严格按底材 DBR 排序，方便社区协作与 Git diff；
  - **通用过滤器 (`rule`)**：支持任意深度 `if / else if / else` 短路分支，每条分支可独立输出显隐（`show` / `hide` / `vanilla`）、光柱样式、右上角小地图星标与掉落音效。

- **搭积木可视化编辑 + 极简 `.gdsf` 文本直发**
  - 桌面端为原生 **.NET 9 WPF** 应用，仅规则画布内嵌本地静态 **WebView2 Blockly**（无 Web 服务、无联网依赖）；
  - 规则直接保存为人类可读的 `.gdsf` 文本，常规规则仅 70~300 字符，可直接复制发 QQ / 微信 / Discord；粘贴导入时自动容错处理全角符号、零宽字符与 Markdown 代码围栏，并支持 `@author("...")` 作者署名追踪。

- **自定义公式 & 外部仓库工具联动（内置标准 `stash` 契约）**
  - 支持括号四则运算、`let` 自定义评分公式与受限集合聚合（`all_of` / `any_of` / `count_of` / `sum_of` / `max_of` / `min_of`），可直接编写诸如：
    - 「紫装在仓库里库存 `< 5` 件时显示光柱」
    - 「掉落装备的 `OA + DA` 大于仓库中全部同底材的最大值时高亮」
  - 内置与具体工具解耦的标准 `stash` 契约，桌面端无需预先安装第三方插件即可直接编辑、模拟并编译仓库联动规则；
  - 采用 `x64/dinput8.dll` 代理加载，与 **[GDIB](https://github.com/limalivy/gdia)**（`x64/winmm.dll`）同进程零冲突正交共存，双方各自独立可用。

- **游戏更新免重装桌面端（运行库热更新）**
  - 规则解析、类型检查、`.sfbin` v3 编译器、无循环栈式 VM、全部属性/枚举元数据与游戏模块指纹均收敛在 `GDSuperFilter.dll` 中；
  - 未来 Grim Dawn 更新版本时，只需在桌面端点击 **「导入新版运行库 DLL (热更新)」** 替换 `GDSuperFilter.dll`，桌面端无需重新下载安装。

- **游戏内原版面板无缝集成 & 毫秒级热重载**
  - 打开游戏原版「战利品过滤器」面板时，在底部嵌入「超级过滤」开关与方案选择器；
  - 在桌面端保存规则后，游戏内自动热重载并实时刷新地上掉落物的显隐、光柱与小地图星标（稳态单物品评估耗时 ~10~20 μs）。

---

## `.gdsf` 规则示例

```gdsf
profile "终局超级过滤示例" {
  fallback: vanilla
}

precision "强化 亡者护卫" @base("gearaccessories/necklaces/c053_necklace") @author("Player") {
  show(beam: epic, map: epic)
}

rule "仓库不足 5 件的紫装显示紫柱" @author("Player") {
  if item.class == legendary && ext.stash.count_same_base(0, 0) < 5 {
    show(beam: legendary, map: legendary, sound: legendary)
  }
}

rule "OA+DA 破仓库纪录高亮，否则特绿高三抗显示" @author("Player") {
  if item.oa + item.da > max_of(ext.stash.same_base(0, 0), e => e.oa + e.da, default: -999999) {
    show(beam: mi_dr, map: mi_dr)
  } else if item.flag.mi && item.res.fire + item.res.cold + item.res.lightning >= 90 {
    show(beam: double_rare, map: double_rare)
  }
}
```

---

## 快速上手（玩家指南）

> **运行环境**：桌面端需安装 [.NET 9 Desktop Runtime (Windows x64)](https://dotnet.microsoft.com/download/dotnet/9.0) 与系统自带 WebView2（Windows 10/11 默认已内置）。可直接前往本仓库 **Releases** 页面下载最新自动构建的 `GDSuperFilter-v*.zip` 解压即用。

### 1. 安装代理与运行库（任选一种）
- **图形界面**：启动 `GDSuperFilterApp.exe`，进入 **「扩展与安装诊断」** 页确认游戏目录与版本指纹匹配，点击 **「安装代理 (x64/dinput8.dll + 运行库)」**；
- **命令行**：在仓库根目录运行：
  ```powershell
  .\tools\install-proxy.ps1 -Install
  ```

### 2. 编辑规则与启用过滤
1. 在桌面端点击 **「刷新游戏词典」**（首次自动离线读取本地游戏 `.arz` / `.arc`，显示真实中英文装备与词缀名）；
2. 在 **「规则编辑器」** 中拖拽积木或直接粘贴社区分享的 `.gdsf` 规则，可用 **「规则模拟器」** 离线测试任意装备与模拟库存；
3. 点击 **「保存并编译 (热重载)」**，勾选 **「启用超级过滤」**。

### 3. 游戏内使用
- 启动 Grim Dawn (x64)，打开原版战利品过滤器面板，在底部即可看到 **「超级过滤」** 勾选框与当前方案；
- 修改规则保存后无需重启游戏，地上掉落物品的显隐、光柱和小地图星标会自动刷新。

### 4. 配套外部仓库联动（可选 · 推荐 GDIB）
- 如果你需要使用 `ext.stash.count_same_base`（库存计数）或 `ext.stash.same_base`（与仓库全部同底材对比公式）等仓库联动规则，推荐安装配套仓库工具 **[GDIB (`https://github.com/limalivy/gdia`)](https://github.com/limalivy/gdia)**；
- GDIB 使用 `x64/winmm.dll`，GDSF 使用 `x64/dinput8.dll`，双方零冲突正交共存，无需额外配置即可自动发现联动；仅使用 GDSF 时也 100% 独立可用。

### 5. 游戏版本更新 / 安全卸载 / 排查日志
- **游戏版本更新**：在桌面端 **「扩展与安装诊断」** 页点击 **「导入新版运行库 DLL (热更新)」** 导入适配新版本的 `GDSuperFilter.dll`；
- **安全卸载**：在桌面端点击 **「安全卸载」**，或运行 `.\tools\install-proxy.ps1 -Uninstall`（内置 `GDSF_DINPUT8_PROXY_V1` 标记保护，绝不误删其他模组文件，且不影响 GDIB 的 `winmm.dll`）；
- **日志与数据目录**：全部位于 `%LOCALAPPDATA%\GDSuperFilter\`
  - 规则方案：`profiles\*.gdsf` 与 `profiles\*.sfbin`
  - 日志文件：`logs\runtime.log`（游戏内运行日志）、`logs\app.log`（桌面端日志）、`logs\dll_perf.log`（原生编译/诊断耗时日志）

---

## 从源码构建与离线测试（开发者指南）

### 前置环境
- **Windows x64**（Windows PowerShell 5.1+）
- **MinGW-w64**（`g++` / `gcc` / `objdump`，加入 `PATH` 或设置 `$env:MINGW_BIN`）
- **.NET 9 SDK**
- **Node.js**（用于运行 Blockly 双向一致性校验门禁）

### 一键编译与全量离线测试

```powershell
# 编译原生 C++17 DLL + WPF 桌面端，并执行全套 6 项自动化测试门禁
.\build.ps1 -Test

# 额外强制校验本机 Grim Dawn x64/Game.dll (63 导出) 与 Engine.dll (18 导出)
.\tools\verify-game-abi.ps1 -RequireGame
```

构建产物位置：
- 原生模块：`build\GDSuperFilter.dll`、`build\dinput8.dll`、`build\sample_stash_provider.dll`
- 桌面端：`app\GDSuperFilter.App\bin\Release\net9.0-windows\GDSuperFilterApp.exe`

---

## 第三方仓库工具接入指南（C ABI v3）

任何第三方装备库/工具（如配套工具 **[GDIB](https://github.com/limalivy/gdia)** 或其他社区插件）只需包含单个纯 C 头文件 [`spec/gdsf_ext_abi.h`](spec/gdsf_ext_abi.h)，**无需手写任何 JSON 清单**，即可接入 GDSF：

- **实现标准 `"stash"` 契约（推荐）**：将 `providerId` 设为 `"stash"` 并实现 `count_same_base(scope, flags)`（返回 `int32`）与 `same_base(scope, flags)`（返回 `collection`），即可**零改规则**兼容所有社区现成的仓库联动 `.gdsf` 规则；
- **注册方式（任选其一，与启动先后顺序无关）**：
  - **Pull 导出**：在外部 DLL 中导出 `const GdsfProviderDesc* gdsf_export_provider(void)`（放到 `%LOCALAPPDATA%\GDSuperFilter\providers\*.dll` 或同进程自动发现）；
  - **Push 注册**：在游戏进程内通过 `GetModuleHandleA("GDSuperFilter.dll")` 获取并调用 `gdsf_register_provider(&desc)`。
- 完整参考实现见 [`tests/sample_provider.cpp`](tests/sample_provider.cpp)。

---

## 仓库结构与文档索引

```text
├── native/src/
│   ├── vm/        # 100% 纯 C++17：Schema、.gdsf 解析/格式化/类型检查/编译器、.sfbin Verifier & VM、模拟桥接
│   ├── game/      # Game.dll / Engine.dll 导出解析、枚举桥接层、属性/光柱/副本评估与游戏 Hook
│   ├── app/       # 无状态 C ABI 导出、热重载运行时与性能日志
│   ├── ui/        # D3D11 Present Overlay（原版过滤面板底部内嵌控件）
│   └── proxy/     # x64 dinput8.dll 代理（6 导出转发，与 GDIB winmm.dll 正交共存）
├── app/           # .NET 9 解决方案（GDSuperFilter.Core 轻量桥接 + GDSuperFilter.App WPF/Blockly + Tests）
├── spec/          # 对外稳定契约：gdsf_ext_abi.h (C ABI v3) 与 vm_spec.json (.sfbin v3)
├── presets/       # 内置 .gdsf 方案与离线调试 Mock 清单示例
├── tests/         # C++ 离线测试（vm_tests / game_abi_test / schema_dump / sample_provider）
├── tools/         # 安装脚本（install-proxy.ps1）与自动化门禁（verify-game-abi.ps1 / verify-blockly-parity.mjs）
└── docs/          # 技术文档目录
```

| 文档 | 目标读者 | 说明 |
| :--- | :--- | :--- |
| [docs/architecture.md](docs/architecture.md) | 开发者 / 贡献者 | 当前 v3 总体架构、DLL 收敛边界、C ABI 导出清单与 GDIB 共存设计 |
| [docs/gdsf_language_spec.md](docs/gdsf_language_spec.md) | 进阶用户 / 开发者 | `.gdsf` 规则语言完整语法、三值 `Unknown` 语义、虚拟 `item` Map 与 `.sfbin` v3 格式 |
| [docs/game-update-checklist.md](docs/game-update-checklist.md) | 维护者 | 适配 Grim Dawn 新版本时的强制核对清单（符号 / ABI / 枚举桥接 / 门禁） |
| [docs/stat-system-analysis.md](docs/stat-system-analysis.md) | 维护者 | Grim Dawn v1.3.1.2 全量装备属性、随机词缀与引擎枚举实证速查表 |
| [docs/reverse-engineering.md](docs/reverse-engineering.md) | 维护者 | `Game.dll` / `Engine.dll` 逆向分析报告、偏移布局与 Hook 链路 |
| [docs/project-plan.md](docs/project-plan.md) | 历史归档 | 早期阶段一架构规划稿（最新实现请以 `architecture.md` 为准） |
| [docs/dsl-vm-review.md](docs/dsl-vm-review.md) | 历史归档 | 早期 DSL/VM 专项审查报告（所列 11 项问题均已修复并纳入回归测试） |
| [AGENTS.md](AGENTS.md) | AI Coding Agents | 面向编程代理的工程红线、构建命令与按需文档加载路由 |
