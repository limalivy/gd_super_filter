# AGENTS.md — Grim Dawn Super Filter (`GDSF`)

本文件遵循精简常驻 + **按需加载（Progressive Disclosure）**原则：仅保留所有任务共享的架构边界、不可违背红线与门禁命令；领域细节与专项核对清单统一放在 `docs/` 与 `spec/` 中，**仅在任务命中对应范围时再读取**。

---

## 1. 模块边界与单一事实来源（Single Source of Truth）

| 目录 / 文件 | 职责与边界 |
| :--- | :--- |
| `native/src/vm/` | **100% 纯 C++17**（零平台/UI/Hook/`game/` 依赖）：权威 Schema、`.gdsf` 词法/语法/格式化/类型检查、`.sfbin` v3 编译器、Verifier、无循环栈式 VM、Provider 注册表与离线模拟桥接 |
| `native/src/game/` | 游戏版本适配层：`Game.dll`/`Engine.dll` 导出解析、**枚举桥接层 (`game_enum_bridge.cpp`)**、属性/副本读取、光柱与游戏 Hook |
| `native/src/app/` | `GDSuperFilter.dll` 入口：18 个无状态纯 C ABI 导出、热重载运行时与性能日志 |
| `native/src/proxy/` | `x64/dinput8.dll` 代理（转发 6 个导出，与 GDIB `x64/winmm.dll` 正交共存） |
| `app/` | 轻量 `.NET 9 WPF` 桌面端：仅保留规则可视化编辑（WPF/Blockly）、ARZ/ARC 词典读取（同步导出 `catalog_expand_map.json`）与部署/热更新；所有编译/语法/校验/诊断均经 `NativeRuntimeBridge` 透传给 `GDSuperFilter.dll` |
| `spec/` | 对外稳定契约：`gdsf_ext_abi.h`（C ABI v3）与 `vm_spec.json`（`.sfbin` v3） |

**唯一事实来源（禁止在其他语言或文件中复制第二份）**：
- 目标游戏版本与模块指纹 → 只能修改 [`native/src/vm/runtime_schema.h`](native/src/vm/runtime_schema.h)
- 全部虚拟 `item` Map 属性、枚举、动作与标准 `stash` 契约 → 只能修改 [`native/src/vm/runtime_schema.cpp`](native/src/vm/runtime_schema.cpp)
- 运行时属性函数指针表 → 由 `prop_table.cpp` 自动从 `getBuiltinPropDescriptors()` 构建
- `app/GDSuperFilter.Core/Resources/fallback_runtime_schema.json` → 由 `build.ps1` 从刚编译出的 `build/GDSuperFilter.dll` 自动导出，**严禁手工编辑**

---

## 2. 全局强制红线（Non-Negotiable Invariants）

- **MUST NOT** 在 C# / JS 中硬编码游戏版本、模块指纹、属性 ID、枚举选项，或重新实现 `.gdsf` 解析器、类型检查器、`.sfbin` 编译器（严禁在 C# 定义 `enum Opcode`）与 VM。
- **MUST NOT** 在 `native/src/vm/` 引入 `windows.h`、`d3d11.h`、`dxgi.h`、`MinHook.h`、`imgui.h` 或 `#include "game/..."`；游戏版本枚举映射严禁放入 `native/src/vm/`，只能留在 `native/src/game/game_enum_bridge.cpp`。
- **MUST NOT** 修改 [`native/src/vm/runtime_schema.cpp`](native/src/vm/runtime_schema.cpp) 中已发布的 VM 冻结规范枚举号与 `.gdsf` 语义关键字（保障历史 `.gdsf` 与 `.sfbin` 零失效）。
- **MUST NOT** 在 `native/src/game/symbols.cpp` 中硬编码任何非零 RVA（必须保持 100% `RVA = 0`，全部通过 `GetProcAddress` 解析导出符号）。
- **MUST** 确保 `GDSuperFilter.dll` 在非 `Grim Dawn.exe` 进程加载时零注入副作用（`gdsf_is_game_attached()` 必须返回 `0`），且无状态 C ABI 侧缓存严禁影响游戏主线程热路径。
- **MUST** 遵循与 [GDIB](https://github.com/limalivy/gdia) 的零强依赖与通用 `spec/gdsf_ext_abi.h` 边界：GDSF 使用 `x64/dinput8.dll`，GDIB 使用 `x64/winmm.dll`，双方通过具名互斥锁 `Local\GD_Tool_HookInit_<pid>` 串行初始化并各自独立可用。
- **MUST NOT** 自动启动 Grim Dawn 游戏进程（所有游戏内实测由用户手动完成）；**MUST NOT** 在仓库内提交本机绝对工作区路径、个人用户名/邮箱或其他隐私数据；除非用户明确要求，**MUST NOT** 执行 `git push`。

---

## 3. 按需加载文档路由（On-Demand Context Loading）

> **加载规则**：默认**不要**一次性通读 `docs/` 全部文档。仅当当前任务命中下表对应范围时，**在修改代码前必须先读取对应必读文档**。

| 任务触发范围 | 编辑前必读（按需加载） | 补充参考（按需） |
| :--- | :--- | :--- |
| 适配新版本 Grim Dawn、或修改 `native/src/game/`、`native/src/vm/runtime_schema.*` | [`docs/game-update-checklist.md`](docs/game-update-checklist.md) | [`docs/stat-system-analysis.md`](docs/stat-system-analysis.md)、[`docs/reverse-engineering.md`](docs/reverse-engineering.md) |
| 修改 `.gdsf` 语法、类型检查、`.sfbin` 字节码、VM 语义或 `native/src/vm/` | [`docs/gdsf_language_spec.md`](docs/gdsf_language_spec.md)、[`spec/vm_spec.json`](spec/vm_spec.json) | [`docs/dsl-vm-review.md`](docs/dsl-vm-review.md)（仅排查历史边界回归时） |
| 修改外部 Provider、标准 `stash` 契约、C ABI 导出或与 GDIB 共存机制 | [`spec/gdsf_ext_abi.h`](spec/gdsf_ext_abi.h)、[`docs/architecture.md`](docs/architecture.md) | [`tests/sample_provider.cpp`](tests/sample_provider.cpp) |
| 修改桌面端 WPF / WebView2 Blockly、词典映射、安装诊断或性能缓存 | [`docs/architecture.md`](docs/architecture.md) | [`tools/verify-blockly-parity.mjs`](tools/verify-blockly-parity.mjs) |

---

## 4. 强制构建与自动化门禁

完成任何代码修改后，**必须**在 Windows PowerShell 中执行以下命令并全部通过（**0 警告、0 失败**）：

```powershell
Stop-Process -Name 'GDSuperFilterApp' -Force -ErrorAction SilentlyContinue
.\build.ps1 -Test
```

`.\build.ps1 -Test` 自动执行全部 6 项机器门禁（禁止跳过）：
1. `build\gdsf_schema_dump.exe` — 验证非游戏进程加载零副作用、导出最新 `fallback_runtime_schema.json`、校验示例 Provider DLL；
2. `build\vm_tests.exe` — 属性零哈希碰撞、关键 `Game.dll` 实证 ID 回归、原生 `.gdsf` 解析/编译与 `sim_bridge` 校验；
3. `build\game_abi_tests.exe` — ABI 结构体布局、枚举桥接与符号表规范校验；
4. `dotnet test` — DLL 驱动 Schema、原生编译/模拟桥接、Provider 发现、热更新与黄金跨端测试；
5. `tools\verify-game-abi.ps1` — `native/src/vm/` 隔离、`symbols.cpp` 全 `RVA=0`、18 个 DLL 导出、C# 禁 `Opcode`、实机 `Game.dll` & `Engine.dll` 交叉核对；
6. `node tools/verify-blockly-parity.mjs` — 基于 DLL 真实 Schema 验证 Blockly 快捷条件 ↔ 自定义公式双向一致与集合聚合往返。
