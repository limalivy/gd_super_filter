# Grim Dawn Super Filter (`GDSF`) v3 系统架构文档

> 本文档描述当前已落地的 **v3 DLL 收敛架构**（替代早期阶段一规划稿 [`project-plan.md`](project-plan.md)）。

---

## 1. 架构总览与收敛边界

GDSF 将所有**与游戏版本强相关、与规则语言/字节码强相关的能力**全部收敛至 `GDSuperFilter.dll`，桌面端保持轻量稳定，使未来 Grim Dawn 版本更新只需热替换 `GDSuperFilter.dll`（无需重装或升级桌面端）。

```mermaid
flowchart LR
    subgraph DESKTOP["桌面端 GDSuperFilter.App (.NET 9 WPF + 本地 WebView2 Blockly)"]
        UI["原生 WPF 界面<br/>规则管理 / 双语模糊选择器 / 模拟器 / 安装与热更新"]
        BLK["WebView2 本地 Blockly 画布<br/>(零网络、零独立后端)"]
        ARZ["ARZ / ARC 离线词典读取<br/>导出 catalog_expand_map.json"]
        BRIDGE["NativeRuntimeBridge<br/>透传 18 个无状态 C ABI"]
        UI <--> BLK
        ARZ --> UI
        UI --> BRIDGE
    end

    subgraph DLL["GDSuperFilter.dll (C++17 / MinGW-w64)"]
        ABI["无状态纯 C ABI (18 导出)<br/>Parse / Format / TypeCheck / Compile / Sim / Inspect / Schema"]
        VM["native/src/vm/ (100% 纯 C++17)<br/>Schema + .gdsf 编译器 + Verifier + 无循环栈式 VM"]
        GAME["native/src/game/<br/>符号解析(RVA=0) + Enum Bridge + Inspector + Hooks"]
        UI_OV["native/src/ui/<br/>D3D11 Present Overlay (原版面板底部嵌入)"]
        ABI --> VM
        GAME --> VM
    end

    subgraph GAME_PROC["Grim Dawn x64 进程"]
        PROXY["x64/dinput8.dll 代理 (6 导出)"]
        EXT["外部仓库 DLL (如 GDIB / 社区插件)<br/>实现 spec/gdsf_ext_abi.h (providerId=stash)"]
        PROXY --> DLL
        EXT <-->|"Push 注册 / Pull 导出"| VM
    end

    BRIDGE -->|"LoadLibrary (零游戏挂载)"| ABI
```

### 职责划分

| 层级 | 拥有职责 | 明确不拥有 |
| :--- | :--- | :--- |
| **`GDSuperFilter.dll` (`native/src/vm/`)** | 权威 Schema（494 属性 + 冻结规范枚举 + 标准 `stash` 契约）、`.gdsf` 词法/语法/格式化/静态类型检查、`.sfbin` v3 编译器、Verifier、无循环栈式 VM、模拟桥接 | 任何 Windows/D3D11/Hook/游戏引擎枚举适配代码 |
| **`GDSuperFilter.dll` (`native/src/game/`)** | `Game.dll`/`Engine.dll` 导出符号解析（全 `RVA=0`）、`game_enum_bridge.cpp` 游戏枚举桥接、掉落物/副本评估、光柱管理与游戏 Hook | 规则编译逻辑 |
| **桌面端 (`app/`)** | WPF UI、WebView2 Blockly 积木编辑、ARZ/ARC 词典解析与 `catalog_expand_map.json` 导出、代理部署与 DLL 热更新 | 任何 `.gdsf` 解析器、类型检查器、`.sfbin` Opcode/编译器、VM 或游戏版本指纹硬编码 |

---

## 2. `GDSuperFilter.dll` 18 个纯 C ABI 导出清单

桌面端在非游戏进程中 `LoadLibrary("GDSuperFilter.dll")` 不会触发任何游戏 Hook（`gdsf_is_game_attached() == 0`），通过以下 18 个无状态导出完成全部核心计算：

| 分类 | 导出符号 | 用途 |
| :--- | :--- | :--- |
| **游戏挂载状态** | `gdsf_attach_game`、`gdsf_is_game_attached` | 仅宿主为 `Grim Dawn.exe` 时自动挂载游戏线程 |
| **权威元数据** | `gdsf_get_schema_json` | 导出版本指纹、推荐代理与标记、494 项属性、枚举、动作选项与标准 `stash` 契约 |
| **词典加速缓存** | `gdsf_set_catalog_map_json` | 桌面端一次性注入 `catalog_expand_map.json`，后续调用传 `"@cached"` 零重复解析（严格隔离于 C ABI 侧，游戏主线程零占用） |
| **`.gdsf` 语法与检查** | `gdsf_parse_profile_json`、`gdsf_parse_rules_json`、`gdsf_format_profile_gdsf`、`gdsf_format_rule_gdsf`、`gdsf_check_rule_json` | 权威双向 AST ↔ `.gdsf` 解析/规范格式化与静态类型检查 |
| **`.sfbin` 编译与模拟** | `gdsf_compile_profile_json`、`gdsf_compile_gdsf_text`、`gdsf_verify_sfbin`、`gdsf_simulate_sfbin` | AST 或 `.gdsf` 文本编译为自校验 `.sfbin` v3，并交由真实 C++ VM 离线模拟 |
| **外部 Provider** | `gdsf_register_provider`、`gdsf_unregister_provider`、`gdsf_get_providers_json`、`gdsf_inspect_provider_dll_json` | Push/Pull 自描述 Provider 管理与离线安全探测 |
| **安装诊断** | `gdsf_inspect_game_dir_json` | 校验游戏目录 `Game.dll`/`Engine.dll` 大小与 PE 时间戳、推荐代理与 GDIB 共存状态 |

---

## 3. 规则运行与游戏内热重载管线

1. **数据存储目录 (`%LOCALAPPDATA%\GDSuperFilter\`)**：
   - `profiles\*.gdsf`：人类可读规则源码（精准规则按规范化底材 DBR 严格升序排列）；
   - `profiles\*.sfbin`：编译后的 `.sfbin` v3 二进制字节码；
   - `catalog_expand_map.json`：桌面端刷新词典时导出的轻量词缀/语义引用展开映射表；
   - `state.json`：超级过滤总开关、当前激活方案名、作者名配置。
2. **游戏内双路热重载 (`native/src/app/runtime.cpp`)**：
   - 运行时同时监测 `profiles\*.sfbin` 与 `profiles\*.gdsf` 的修改时间；
   - 当 `.gdsf` 比 `.sfbin` 更新（或仅有 `.gdsf` 文件）时，游戏内直接加载 `catalog_expand_map.json` 并调用 `vm::compileGdsfText()` 实时编译加载；
   - 单物品评估缓存键为 `(objectId, ruleVersion, extStateHash, playerMasteryMask)`，角色专精或外部仓库状态变更时自动精准失效，稳态评估耗时 ~10~20 μs。
3. **桌面端热更新运行库**：
   - `NativeRuntimeBridge.ReplaceAndReloadRuntimeDll()` 先卸载旧 DLL 句柄再安全覆写 `%LOCALAPPDATA%\GDSuperFilter\GDSuperFilter.dll` 并重新加载 Schema，实现游戏升级后零重装桌面端。

---

## 4. 外部扩展契约（C ABI v3）与 GDIB 正交共存

### 4.1 厂商中立的标准 `"stash"` 契约
- `GDSuperFilter.dll` 的权威 Schema 内置标准外部仓库契约 `providerId = "stash"`，声明两个接口：
  - `ext.stash.count_same_base(scope, flags) -> int32`
  - `ext.stash.same_base(scope, flags) -> collection`
- 桌面端 Blockly 与编译器直接消费该内置契约，**不耦合任何特定仓库工具**；任何实现 `spec/gdsf_ext_abi.h`（`providerId = "stash"`）的第三方仓库工具（如官方配套工具 **[GDIB](https://github.com/limalivy/gdia)**）接入后，社区现有规则零修改即生效。
- 缺失 Provider、调用失败或参数越界时，VM 按 Kleene 三值 `Unknown` 保守降级（不误隐藏掉落），连续失败 16 次自动熔断。

### 4.2 与 GDIB 的同进程共存机制
- **代理入口正交**：GDSF 使用 `x64/dinput8.dll`（6 导出转发），GDIB 使用 `x64/winmm.dll`（180 导出转发），文件层面零冲突；
- **Hook 初始化串行化**：双方使用具名进程级互斥锁 `Local\GD_Tool_HookInit_<pid>` 串行执行 MinHook 与 D3D11 初始化，消除同帧竞争；
- **独立可用**：只装 GDSF 或只装 GDIB 均 100% 独立正常运行；同时安装时，通过 `gdsf_export_provider()` / `gdsf_register_provider()` 双向顺序无关发现并联动。

---

## 5. 桌面端与 Blockly 性能边界

- `loadRuleIntoWorkspace` 使用 `Blockly.Events.disable()` / `enable()` 屏蔽切换规则时的异步事件风暴，真实编辑使用 50 ms 防抖；
- 桌面端启动后在后台线程一次性同步 `catalog_expand_map.json` 至 DLL 侧 `AbiCatalogCache`，后续格式化/检查/编译仅传 7 字节 `"@cached"` 标记；
- `NativeRuntimeBridge` 对查询类 ABI 采用预分配缓冲单次调用（仅返回 `-2` 缓冲区不足时扩容重试），规则切换耗时控制在 2~6 ms 内；
- 性能日志分别输出至 `logs\app.log`、`logs\dll_perf.log`、`logs\runtime.log`。
