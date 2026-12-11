# Grim Dawn 版本升级与属性/枚举核对清单（按需加载）

> **触发条件**：每当适配新版本 Grim Dawn，或修改 `native/src/game/`、`native/src/vm/runtime_schema.*` 时，**必须逐项核对以下清单并记录实证结论，严禁猜测任何 ID 或偏移**。

---

## 1. 导出符号与内存布局核对

1. **导出符号检查（100% `RVA = 0`）**：
   - 使用 `objdump -p` 核对新版 `x64/Game.dll` 与 `x64/Engine.dll` 的全部导出符号；
   - 确认 [`native/src/game/symbols.cpp`](../native/src/game/symbols.cpp) 中全部条目保持 `RVA = 0`，且运行 `.\tools\verify-game-abi.ps1 -RequireGame` 全部命中。
2. **ABI 结构体与虚表偏移核对**：
   - 反汇编核对 [`native/src/game/abi.h`](../native/src/game/abi.h) 中的：
     - `ItemReplicaInfo` 尺寸与全部字段偏移；
     - `CharAttrAccumBuf`、`CombatAttrAccumBuf`、`SkillAttrAccumBuf`、`ConvAttrAccumBuf` 尺寸；
     - `ItemEquipment` 字段偏移常量（如 `RacialBonus`、`PetBonus`、`ItemSkillAugment`、`ItemSkillModifiers`、光柱槽位 `Item+0xB78` 等）与虚表槽位偏移。
3. **版本与指纹唯一事实源同步**：
   - 仅在 [`native/src/vm/runtime_schema.h`](../native/src/vm/runtime_schema.h) 更新 `kTargetGameVersion` 与 `Game.dll` / `Engine.dll` 的文件大小及 PE `TimeDateStamp`；
   - 同步更新 [`game-version.json`](../game-version.json) 与 [`docs/stat-system-analysis.md`](stat-system-analysis.md)。

---

## 2. 游戏内属性与枚举桥接核对（VM 规范号永久冻结）

1. **VM 层规范枚举永久冻结**：
   - [`native/src/vm/runtime_schema.cpp`](../native/src/vm/runtime_schema.cpp) 中已发布的 GDSF 规范 ID（`quality`、`item_type`、`weapon_type`、`char_stat`、`combat_stat`、`skill_stat`、`conversion`）与 `.gdsf` 语义关键字（`legendary`、`epic`、`amulet`、`shield` 等）**严禁随游戏更新改号**，确保历史 `.gdsf` 与 `.sfbin` 零失效。
2. **枚举桥接层严格归属 `native/src/game/`**：
   - 若新版本 `Game.dll` 重排了任意内部枚举，**只能在 [`native/src/game/game_enum_bridge.cpp`](../native/src/game/game_enum_bridge.cpp) 中更新映射表**，严禁把游戏适配或枚举桥接代码放入 `native/src/vm/`。
3. **逐项比对实证枚举映射**：
   必须逐项核对新版 `Game.dll` 实际枚举值与 [`game_enum_bridge.cpp`](../native/src/game/game_enum_bridge.cpp) 中的全部转换函数：
   - `CharAttributeType` → `gdsfCharAttrToGame`
   - `CombatAttributeType` 与 `DamageType (1=Abs, 2=Dur)` → `gdsfCombatAttrToGame` / `gdsfDamageTypeToGame`
   - `SkillAttributeType` → `gdsfSkillAttrToGame`
   - `ItemClassification`、`Item_Type`、`Weapon_Type` → `gameClassToGdsf` / `gdsfQualityToGameClass` / `gameItemTypeToGdsf` / `gameWeaponTypeToGdsf`
4. **确认全链路 100% 走桥接层**：
   - 核对 [`item_inspector.cpp`](../native/src/game/item_inspector.cpp)、[`replica_evaluator.cpp`](../native/src/game/replica_evaluator.cpp)、[`hooks.cpp`](../native/src/game/hooks.cpp) 与 [`beam_manager.cpp`](../native/src/game/beam_manager.cpp)，确认所有 `Game.dll` 枚举读写 100% 经过 `game_enum_bridge`，无散落硬编码魔数。
5. **随机词缀与装备范围核对**：
   - 确认本过滤器仍严格仅作用于 `GAME::ItemEquipment`（非装备由 RTTI 拦截，UI 品质枚举仅含装备品质）；
   - 若游戏新增随机生成的装备属性，先经 ARZ + `Game.dll` 实证确认为随机生成值后再补全至 [`runtime_schema.cpp`](../native/src/vm/runtime_schema.cpp)（固定底材属性不强行冗余暴露）。

---

## 3. 非游戏进程加载与门禁验收

1. **零副作用核对**：
   - 确认 `GDSuperFilter.dll` 的 `DllMain` 在非 `Grim Dawn.exe` 进程中加载时严禁启动游戏 Hook / D3D11 初始化线程（`gdsf_is_game_attached()` 返回 `0`）。
2. **禁止手改自动产物**：
   - `app/GDSuperFilter.Core/Resources/fallback_runtime_schema.json` 必须通过运行 `.\build.ps1 -Test` 自动重新导出。
3. **全套验证必须 0 警告 0 失败**：
   ```powershell
   Stop-Process -Name 'GDSuperFilterApp' -Force -ErrorAction SilentlyContinue
   .\build.ps1 -Test
   .\tools\verify-game-abi.ps1 -RequireGame
   ```
4. **实机回归（由用户手动启动游戏验证）**：
   - 验证原版面板底部「超级过滤」开关、中英文切换一致性、地上光柱热更新、与 [GDIB](https://github.com/limalivy/gdia)（`x64/winmm.dll`）同进程共存及 `ext.stash.*` 联动查询。
