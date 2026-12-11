# Grim Dawn 战利品过滤器与超级过滤（Super Filter）逆向分析报告

> 目标版本：**Grim Dawn v1.3.1.2 (x64)**（含 AoM / FG / FoA `GDX3` 资料片，Steam Build `26655545`）
> 分析方法：参照 [GDIB](https://github.com/limalivy/gdia) 的纯导出符号定位、MSVC x64 ABI 校验与 D3D11 Overlay 架构经验，基于 `Game.dll`、`Engine.dll` 静态反汇编与 `.arz`/`.arc` 游戏数据库交叉验证，**不解包、不修改 `Grim Dawn.exe`**。

---

## 0. 模块指纹与边界结论

| 模块 | 文件大小 (Bytes) | PE TimeDateStamp | 导出数 | 说明 |
| --- | ---: | --- | ---: | --- |
| `x64/Game.dll` | `11,383,296` | `0x6AF774A6` | 25,116 | 游戏逻辑核心：过滤判定、光柱创建/销毁/开关、小地图数据收集、物品属性/描述/品质 |
| `x64/Engine.dll` | `4,486,656` | `0x6AF7742E` | 6,286 | 引擎核心：对象管理、实体可见性、2D/UI 纹理绘制与缩放、贴图加载、本地化 |
| `x64/Grim Dawn.exe` | `4,693,576` | — | — | 客户端外壳与 UI 逻辑；`.text` 受 SteamStub（`.bind`）保护，但 `.rdata` 与 IAT 完整可见 |

**核心架构结论**：
`Grim Dawn.exe` 负责 HUD / 地面标签绘制 / 过滤器面板交互 / 小地图渲染，但**所有关键决策与底层渲染调用全部通过 `Game.dll` 与 `Engine.dll` 的公开导出符号完成**。因此，实现“超级过滤（含自定义显示规则、光柱、小地图图标、以及集成在原版战利品过滤器面板内的开关）”完全不需要碰 `Grim Dawn.exe` 代码段，全部可以通过 **Hook `Game.dll` + `Engine.dll` 导出符号 + D3D11 Present Overlay** 干净实现。

---

## 1. 整体架构与调用链路

```mermaid
flowchart TD
    EXE["Grim Dawn.exe (HUD / 地面捕获 / 小地图 / 过滤面板)"]

    EXE -->|"每帧地面物品过滤"| PASS["Game.dll: Item::PassLootFilter(ItemIgnore)"]
    EXE -->|"同步隐藏/显示光柱"| TOGGLE["Game.dll: Item::ToggleLootBeam(bool)"]
    EXE -->|"读取标签文字/颜色"| DESC["Game.dll: Item::GetGameDescription / GetDropClassification / GameEngine::GetItemColor"]
    EXE -->|"每帧小地图收集"| DETAIL["Game.dll: GameEngine::GetDetailMapData(...)"]
    EXE -->|"过滤器面板读写 42 项开关"| PLF["Game.dll: Player::GetLootFilter / SetLootFilter / SetLootFilterDefaults"]
    EXE -->|"绘制过滤面板背景贴图"| RENDER["Engine.dll: GraphicsCanvas::RenderRect / RenderStyledRect"]

    DETAIL -->|"遍历视锥实体 vtable+0x58"| APPEND["Game.dll: Item::AppendDetailMapData(vector<MinimapGameNugget>&)"]
    APPEND -->|"复查过滤"| PASS
    APPEND -->|"查表取小地图图标"| MAP["GameEngine + 0x1B48 (m_itemClassInfoMap)"]

    PHYS["Game.dll: Item::PhysicsUpdate / UpdateSelf"] -->|"落地/刷新创建常驻光柱"| BEAM_LOOP["Game.dll: Item::CreateBeamLoop()"]
    BEAM_LOOP -->|"查表取 beamLoop DBR"| MAP
    BEAM_LOOP -->|"生成并挂载 EffectEntity"| BEAM_PTR["Item + 0xB78 (m_beamLoop)"]
    TOGGLE -->|"beam->SetVisibility(show)"| BEAM_PTR

    PICKUP["Game.dll: Item::OnPickup(Character*)"] -->|"销毁 m_beamLoop / m_sparkle"| BEAM_END["Game.dll: Item::CreateBeamEnd()"]
```

---

## 2. 战利品过滤器核心逻辑（`Game.dll`）

### 2.1 过滤配置存储（`GAME::Player`）

| 导出函数 | MSVC 修饰名 | RVA (1.3.1.2) | 说明 |
| --- | --- | --- | --- |
| `bool Player::GetLootFilter(LootFilterOption)` | `?GetLootFilter@Player@GAME@@QEAA_NW4LootFilterOption@2@@Z` | `0x003CDFF0` | 读取当前过滤位图第 `edx` 位 |
| `void Player::SetLootFilter(LootFilterOption, bool)` | `?SetLootFilter@Player@GAME@@QEAAXW4LootFilterOption@2@_N@Z` | `0x003CE020` | 设置/清除当前过滤位图第 `edx` 位 |
| `void Player::SetLootFilterDefaults()` | `?SetLootFilterDefaults@Player@GAME@@QEAAXXZ` | `0x003CE050` | 从默认位图拷贝全部 `0x2A`（42）位 |

**`GAME::Player` 内存布局**：
- `Player + 0x4C00`：`std::vector<bool>`（MSVC `_Vb_val`，`+0x4C00` 为 `uint32_t*` 位数组指针，`+0x4C18` 为元素数量 `0x2A = 42`）——当前过滤配置。
- `Player + 0x4C20`：`std::vector<bool>`——默认过滤配置。
- 存档序列化：`Player::SaveNewFormatData`（`0x3DB4A1`）按 `[player+0x4C18]` 写入最多 42 字节布尔值；`Player::LoadNewFormatData`（`0x3D8F99`）忽略 `>= 0x2A` 的索引。
- **重要约束**：不要扩充 `Player + 0x4C00` 超过 42 位，避免污染原生 `player.gdc` 存档格式；“超级过滤”的开关与规则应独立存储在外部配置（如 `%LOCALAPPDATA%\GDSuperFilter\`，可按角色名或全局保存）。

### 2.2 `ItemClassification` 完整枚举（0..17）

由 `GameEngine::ResolveItemClassificationEnum`（`0x2E7E60`）与 `GameEngine::LoadFromDatabase`（`0x2C9D38..0x2CE440`）完整确认：

| 值 | 名称 | 对应物品 / 颜色代码 | 默认光柱 / 小地图图标（`records/game/gameiteminfo.dbr`） |
| ---: | --- | --- | --- |
| `0` | `Common` | 普通白装 `{^w}` | 无光柱 / 无小地图图标 |
| `1` | `Magical` | 魔法黄装 `{^y}` | 无光柱 / 无小地图图标 |
| `2` | `Rare` | 稀有绿装 / 怪物专属 MI `{^g}` | 无光柱 / 无小地图图标 |
| `3` | `Epic` | 史诗蓝装 `{^b}` | `lootbeam_epic_01.dbr` / `mapsymbol_item_epic.tex` |
| `4` | `Legendary` | 传奇紫装 `{^i}` | `lootbeam_legendary_01.dbr` / `mapsymbol_item_legendary.tex` |
| `5` | `Broken` | 破损装备 `{^m}` | **在 `PassLootFilter` 入口直接返回 `false`** |
| `6` | `Potion` | 药水 `{^r}` | 始终通过过滤 |
| `7` | *(Consumable/Gold)* | 铁币等基础掉落 | 始终通过过滤 |
| `8` | `Relic` | 镶嵌物/组件 `{^o}` | 受 `LootFilterOption` Bit 17（`tagLootFilter38`）独立控制 |
| `9` | `Quest` | 任务物品 `{^p}` | 始终通过过滤；`Item::IncludeInMinimap()` 仅对 `== 9` 返回 `true` |
| `10` | `Artifact` | 遗物 `{^c}` | 始终通过过滤 |
| `11` | `ArtifactFormula` | 蓝图/配方 `{^o}` | 始终通过过滤 |
| `12` | `Scroll` | 卷轴 `{^r}` | 始终通过过滤 |
| `13` | `Lore` | 笔记/传说 `{^q}` | 始终通过过滤 |
| `14` | `Enchantment` | 附魔/药膏 `{^l}` | 始终通过过滤 |
| `15` | `Potion2` | 特殊药剂/消耗品 `{^r}` | 始终通过过滤 |
| `16` (`0x10`) | `DoubleRare` | 双绿（前后缀均为 Rare，基底非 Rare） | `lootbeam_doublerare_01.dbr` / `mapsymbol_item_doublerare.tex` |
| `17` (`0x11`) | `MonsterDoubleRare` | 双绿特绿 MI（前后缀与基底均为 Rare） | `lootbeam_doubleraremonsterinfrequent_01.dbr` / `mapsymbol_item_doubleraremonsterinfrequent.tex` |

> 注：`Item + 0x878` 存有效品质（含词缀影响），`Item + 0x87C` 存基底品质（不含词缀，用于判定 MI），`Item + 0x880` 存前缀品质，`Item + 0x884` 存后缀品质。`Item::GetDropClassification()`（`0x323E40`）在前后缀均为 `2` 时返回 `16` 或 `17`。

### 2.3 `Item::PassLootFilter` 完整判定流程（`0x003272E0`）

**签名与符号**：
- 修饰名：`?PassLootFilter@Item@GAME@@QEBA_NW4ItemIgnore@InGameUIActorCapture@2@@Z`
- 原型：`bool GAME::Item::PassLootFilter(GAME::InGameUIActorCapture::ItemIgnore ignoreMode) const`
- x64 ABI：`RCX = const Item* this`，`EDX = int ignoreMode`，返回值 `AL`（`bool`）。

**参数 `ItemIgnore` 枚举含义**（反汇编 `0x32731D..0x327354` 实证）：

| 值 | 含义 | 行为 |
| ---: | --- | --- |
| `0` | `None`（正常过滤） | 进入完整 42 位过滤逻辑（`AppendDetailMapData` 也传 `0`） |
| `1` | `All`（按住 Alt 显示全部） | 除 `Broken (5)` 外直接返回 `true` |
| `2` | `IgnoreCommon`（隐藏白装模式） | `classification != 0 && classification != 5` |
| `3` | `QuestAndLoreOnly`（关闭地面显示） | 仅 `classification == 9 (Quest) || classification == 13 (Lore)` 返回 `true` |

**正常模式（`ignoreMode == 0`）四阶段判定逻辑**：
1. **特殊类别短路**（`0x327368..0x327393`）：
   - 若 `gGameEngine->GetMainPlayer() == nullptr`：返回 `true`。
   - 若 `cls` ∈ `{6, 7, 9, 10, 11, 12, 13, 14, 15}`（药水、任务、遗物、配方、卷轴、笔记、附魔等）：直接返回 `true`。
   - 若 `cls == 8`（镶嵌物）：直接返回 `bit[17]`（`tagLootFilter38`）。
2. **第一关：品质 / 稀有度 + 强制放行（OR 关系，0x327398..0x3274AD）**：
   - `qualityMatch` 为任意命中以下已勾选条件：`Common(0)`、`Magical(1)`、`Rare(2)`、`MI(base==2, bit 3)`、`Epic(4)`、`Legendary(5)`、`Ascended(HasAscendantBonus, bit 39)`、`Sets(obj+0x1458 != 0, bit 6)`。
   - **强制放行短路（无视后续 Type/Damage/Character 限制直接返回 `true`）**：
     - `bit[7]`（始终显示独特物品）且 `cls == 3 || cls == 4`；
     - `bit[38]`（总是显示双稀有词缀掉落）且 `prefixClass == 2 && suffixClass == 2`。
   - 若 `qualityMatch == false`：直接返回 `false`。
3. **第二关：装备类型（OR 关系，0x3274B3..0x3275F5）**：
   - 检查 `Weapon::GetWeaponType()`（`vtable+0x6B0`）、`Weapon::IsTwoHandedMeleeWeapon()`（`vtable+0x690`）与 `Item::GetItemType()`（`vtable+0x550`）。
   - 对应 `bit[8..16]`（单手近战、双手近战、单手远程、双手远程、匕首/权杖、施法副手、盾牌、护甲、饰品）。若未命中任何已勾选类型，直接返回 `false`。
4. **第三关：伤害与角色属性（OR 关系，全未勾选则默认放行，0x3275F7..0x327D60）**：
   - 若 `bit[18..37]` 与 `bit[40..41]` 均未勾选（`r14b == 0`），直接返回 `true`。
   - 若勾选了任意至少一项，则只要命中其中任意一项（`IsDamageTypePresent` / `HasPetBonus` / `HasMastery` / `IsCharacterAttributePresent` / `IsSkillAttributePresent` / `IsDefenseTypePresent` / `IsRetaliationPresent`）即返回 `true`，否则返回 `false`。

### 2.4 全部 42 个 `LootFilterOption` 位索引对照表

| Bit | 字节偏移 & 掩码 | 本地化 Tag | 中文名称 | 英文名称 | 底层判定逻辑 |
| ---: | --- | --- | --- | --- | --- |
| 0 | `+0x0 & 0x01` | `tagLootFilter01` | 普通 | Common | `cls == 0` |
| 1 | `+0x0 & 0x02` | `tagLootFilter02` | 魔法 | Magic | `cls == 1` |
| 2 | `+0x0 & 0x04` | `tagLootFilter03` | 稀有 | Rare | `cls == 2` |
| 3 | `+0x0 & 0x08` | `tagLootFilter04` | 专属掉落 | Monster Infrequent | `GetItemClassification(false) == 2` |
| 4 | `+0x0 & 0x10` | `tagLootFilter05` | 史诗 | Epic | `cls == 3` |
| 5 | `+0x0 & 0x20` | `tagLootFilter06` | 传奇 | Legendary | `cls == 4` |
| 6 | `+0x0 & 0x40` | `tagLootFilter07` | 套装 | Sets | `ItemEquipment + 0x1458 != nullptr` |
| 7 | `+0x0 & 0x80` | `tagLootFilter08` | 始终显示独特物品 | Always Show Uniques | `cls == 3 \|\| cls == 4`（短路返回 `true`） |
| 8 | `+0x0 & 0x100` | `tagLootFilter09` | 单手近战武器 | 1h Melee | `Weapon_Type ∈ {2,3,4,7}` |
| 9 | `+0x0 & 0x200` | `tagLootFilter10` | 双手近战武器 | 2h Melee | `Weapon::IsTwoHandedMeleeWeapon()` |
| 10 | `+0x0 & 0x400` | `tagLootFilter11` | 单手远程武器 | 1h Ranged | `Weapon_Type == 13` |
| 11 | `+0x0 & 0x800` | `tagLootFilter12` | 双手远程武器 | 2h Ranged | `Weapon_Type == 8` |
| 12 | `+0x0 & 0x1000` | `tagLootFilter13` | 匕首/权杖 | Dagger/Scepter | `Weapon_Type ∈ {5,6,9}` |
| 13 | `+0x0 & 0x2000` | `tagLootFilter14` | 施法型副手 | Caster Off-Hand | `Weapon_Type == 12` |
| 14 | `+0x0 & 0x4000` | `tagLootFilter15` | 盾牌 | Shield | `Weapon_Type == 11` |
| 15 | `+0x0 & 0x8000` | `tagLootFilter16` | 护甲 | Armor | `Item_Type ∈ {1,3,4,5,7,14}`（头/胸/腿/脚/手/肩） |
| 16 | `+0x0 & 0x10000` | `tagLootFilter17` | 饰品 | Accessories | `Item_Type ∈ {2,6,13,15}`（项链/戒/腰带/勋章） |
| 17 | `+0x0 & 0x20000` | `tagLootFilter38` | 镶嵌物 | Components | `cls == 8`（单独分支直接返回） |
| 18 | `+0x0 & 0x40000` | `tagLootFilter18` | 物理 | Physical | `IsDamageTypePresent(2 \|\| 0x3C)` |
| 19 | `+0x0 & 0x80000` | `tagLootFilter19` | 穿刺 | Pierce | `IsDamageTypePresent(4 \|\| 3 \|\| 0x3C)` |
| 20 | `+0x0 & 0x100000` | `tagLootFilter20` | 火焰 | Fire | `IsDamageTypePresent(6 \|\| 0x3A \|\| 0x3C)` |
| 21 | `+0x0 & 0x200000` | `tagLootFilter21` | 冰冷 | Cold | `IsDamageTypePresent(5 \|\| 0x3A \|\| 0x3C)` |
| 22 | `+0x0 & 0x400000` | `tagLootFilter22` | 闪电 | Lightning | `IsDamageTypePresent(8 \|\| 0x3A \|\| 0x3C)` |
| 23 | `+0x0 & 0x800000` | `tagLootFilter23` | 酸性 | Acid | `IsDamageTypePresent(7 \|\| 0x3C)` |
| 24 | `+0x0 & 0x1000000` | `tagLootFilter24` | 活力 | Vitality | `IsDamageTypePresent(9 \|\| 0x3C)` |
| 25 | `+0x0 & 0x2000000` | `tagLootFilter25` | 虚化 | Aether | `IsDamageTypePresent(0xB \|\| 0x3C)` |
| 26 | `+0x0 & 0x4000000` | `tagLootFilter26` | 混乱 | Chaos | `IsDamageTypePresent(0xA \|\| 0x3C)` |
| 27 | `+0x0 & 0x8000000` | `tagLootFilter27` | 流血 | Bleed | `IsDamageTypePresent(0xF \|\| 0x3C)` |
| 28 | `+0x0 & 0x10000000` | `tagLootFilter28` | 战宠加成 | Pet Bonuses | `HasPetBonus()` |
| 29 | `+0x0 & 0x20000000` | `tagLootFilter29` | 我的专精 | My Masteries | `HasMastery(*player, true)` |
| 30 | `+0x0 & 0x40000000` | `tagLootFilter30` | 其他专精 | Other Masteries | `HasMastery(*player, false)` |
| 31 | `+0x0 & 0x80000000` | `tagLootFilter31` | 速度 | Speed | `IsCharacterAttributePresent(0xD..0x10)` |
| 32 | `+0x4 & 0x001` | `tagLootFilter32` | 冷却减少 | Cooldown Reduction | `IsSkillAttributePresent(1)` |
| 33 | `+0x4 & 0x002` | `tagLootFilter33` | 暴击伤害 | Crit Damage | `IsDamageTypePresent(0x3B)` |
| 34 | `+0x4 & 0x004` | `tagLootFilter34` | 攻击能力 | Offensive Ability | `IsCharacterAttributePresent(0x15 \|\| 0x16)` |
| 35 | `+0x4 & 0x008` | `tagLootFilter35` | 防御能力 | Defensive Ability | `IsCharacterAttributePresent(0x17 \|\| 0x18)` |
| 36 | `+0x4 & 0x010` | `tagLootFilter36` | 抗性 | Resistances | `IsDefenseTypePresent(20 种抗性)` |
| 37 | `+0x4 & 0x020` | `tagLootFilter37` | 反击 | Retaliation | `IsRetaliationPresent()` |
| 38 | `+0x4 & 0x040` | `tagLootFilter39` | 总是显示双稀有词缀掉落 | Always Show Double Rares | `prefix==2 && suffix==2`（短路返回 `true`） |
| 39 | `+0x4 & 0x080` | `tagLootFilter40` | 飞升 | Ascended | `HasAscendantBonus()`（`ItemEquipment+0x1568 != 0`） |
| 40 | `+0x4 & 0x100` | `tagLootFilter41` | 生命 | Health | `IsCharacterAttributePresent(4)` |
| 41 | `+0x4 & 0x200` | `tagLootFilter42` | 生命回复 | Health Regeneration | `IsCharacterAttributePresent(6)` |

---

## 3. 地面装备显示、光柱效果与小地图显示逻辑

### 3.1 `GameEngine::m_itemClassInfoMap` 全局样式表（`gGameEngine + 0x1B48`）

`GameEngine::LoadFromDatabase`（`0x2C9D38..0x2CE440`）读取 `records/game/gameiteminfo.dbr`，把 0..17 共 18 种品质的展示资产装入 `std::map<ItemClassification, ItemClassDisplayInfo>`（红黑树头节点指针位于 `gGameEngine + 0x1B48`）：

| RB-Tree 节点偏移 | 字段类型 | 含义 |
| ---: | --- | --- |
| `+0x00 / +0x08 / +0x10` | `Node*` | `left / parent / right` |
| `+0x19` | `uint8_t` | `isNil` |
| `+0x20` | `int32_t` | `key`（`ItemClassification` `0..17`） |
| `+0x28` | `std::wstring` (32B) | `colorText`（如 `{^i}`、`{^g}`） |
| `+0x48` | `float[4]` | `color` (RGBA) |
| `+0x58` | `float[4]` | `highlightColor` (RGBA) |
| `+0x68` | `std::string` (32B) | `sparkle` 粒子 DBR |
| `+0x88` | `std::string` (32B) | `beamLoop` 常驻光柱 DBR |
| `+0xA8` | `std::string` (32B) | `beamEnd` 拾取消散光柱 DBR |
| `+0xC8` | `std::string` (32B) | `dropSound` 掉落音效 DBR |
| `+0xE8` | `std::string` (32B) | `ascendedSymbol` 飞升角标贴图路径 |
| `+0x108` | `int32_t` | 类型标志 |
| `+0x110` | `const GraphicsTexture*` | `mapNugget` 小地图图标贴图指针（为 `nullptr` 则默认不显示小地图图标） |
| `+0x118` | `const GraphicsTexture*` | `itemBackground` 物品栏底图指针 |

### 3.2 地面装备标签显示与交互

`Grim Dawn.exe` 通过以下导出接口完成地面装备过滤、标签绘制和点击拾取：
1. `GAME::Item::PassLootFilter(ItemIgnore)`（`?PassLootFilter@Item@GAME@@QEBA_NW4ItemIgnore@InGameUIActorCapture@2@@Z`）决定是否显示地面标签与允许点击。
2. `GAME::Item::GetDropClassification()`（`?GetDropClassification@Item@GAME@@QEBA?AW4ItemClassification@2@XZ`）与 `GAME::GameEngine::GetItemColor(ItemClassification)` / `GetItemColorText(ItemClassification)` 决定标签颜色。
3. `GAME::Item::GetGameDescription(bool skipColor, bool ...)`（虚表 `+0x340`）生成标签文本（`skipColor == false` 时自动在开头拼入颜色码 `{^x}`）。
4. `GAME::Item::ToggleLootBeam(bool show)` 同步控制光柱可见性。

**Super Filter Hook 策略**：
- Hook `Item::PassLootFilter`：
  - 当 `ignoreMode == 1`（按住 Alt 显示全部）时，保持原版逻辑（或按配置决定）。
  - 当 `ignoreMode == 0` 且**超级过滤已开启**时：以 `Object::GetObjectId()` 为键查结果缓存（规则版本号变更时清空缓存），按用户规则引擎返回 `show / hide / fallback-to-vanilla`。
  - **额外能力**：若希望超级过滤命中的低品质装备也能改变标签颜色，还可选择性 Hook `Item::GetDropClassification` 或 `Item::GetGameDescription`（在文本前注入 `{^x}` 颜色码）。

### 3.3 光柱效果（Loot Beam）完整生命周期

| 关键导出函数 / 字段 | 修饰名 / 偏移 | 职责 |
| --- | --- | --- |
| `Item::CreateBeamLoop()` | `?CreateBeamLoop@Item@GAME@@IEAAXXZ` (`0x3241F0`) | 物品落地（`PhysicsUpdate`）或 `UpdateSelf` 中 `m_beamRequested && !m_beamLoop` 时触发；从 `m_itemClassInfoMap` 取 `beamLoop`，调 `ObjectManager::CreateObject` 创建 `EffectEntity` 存入 `Item+0xB78`，并通过 `Entity::Attach`（虚表 `+0x168`）挂载到物品 |
| `Item::CreateBeamEnd()` | `?CreateBeamEnd@Item@GAME@@IEAAXXZ` (`0x324420`) | 拾取时（`Item::OnPickup`）触发；创建 `beamEnd` 的 `EffectEntity`，`AddToWorld`（虚表 `+0x2F0`）并 `EffectEntity::StartEmitting()` 播放一次性消散特效 |
| `Item::ToggleLootBeam(bool)` | `?ToggleLootBeam@Item@GAME@@QEAAX_N@Z` (`0x324660`) | 若 `Item+0xB78 != nullptr`，尾调用 `beam->SetVisibility(bool)`（`Entity` 虚表 `+0x1F8`） |
| `Item::OnPickup(Character*)` | `?OnPickup@Item@GAME@@UEAAXPEAVCharacter@2@@Z` (`0x328040`) | 卸载并调用 `ObjectManager::DestroyObjectEx` 销毁 `Item+0xB78`（光柱）与 `Item+0xB70`（闪烁），然后调用 `CreateBeamEnd()` |
| `Item::PlayDropSoundWorld(PhysicsSurface)` | `?PlayDropSoundWorld@Item@GAME@@UEAAXW4PhysicsSurface@2@@Z` (`0x325240`) | 物品落地时播放掉落音效（`Item+0xB30 / 0xB50 / 0xB58`） |

**`GAME::Item` 光柱相关成员偏移**：
- `Item + 0xB70`：`EffectEntity* m_sparkle`（闪烁粒子）
- `Item + 0xB78`：`EffectEntity* m_beamLoop`（常驻光柱粒子）
- `Item + 0xB80`：`EffectEntity* m_beamEnd`（临时消散粒子）
- `Item + 0xB88`：`bool m_beamRequested`（落地后置 `1`）

**游戏内置可用光柱特效资源（可直接复用，无需打包自定义资产）**：

| 样式名 | 常驻光柱 DBR（`beamLoop`） | 拾取消散 DBR（`beamEnd`） | 对应掉落音效 DBR |
| --- | --- | --- | --- |
| 蓝色（Epic） | `records/fx/itemfx/lootbeam_epic_01.dbr` | `records/fx/itemfx/lootbeamend_epic_01.dbr` | — |
| 紫色（Legendary） | `records/fx/itemfx/lootbeam_legendary_01.dbr` | `records/fx/itemfx/lootbeamend_legendary_01.dbr` | `records/sounds/items/spak_itemdrop_legendary.dbr` |
| 绿色双稀有（DoubleRare） | `records/fx/itemfx/lootbeam_doublerare_01.dbr` | `records/fx/itemfx/lootbeamend_doublerare_01.dbr` | `records/sounds/items/spak_itemdrop_doublerare.dbr` |
| 特绿双稀有（MI DoubleRare） | `records/fx/itemfx/lootbeam_doubleraremonsterinfrequent_01.dbr` | `records/fx/itemfx/lootbeamend_doubleraremonsterinfrequent_01.dbr` | `records/sounds/items/spak_itemdrop_doubleraremonsterinfrequent.dbr` |
| 飞升双稀有（Ascendant DR） | `records/fx/itemfx/lootbeam_doublerareascended_01.dbr` | `records/fx/itemfx/lootbeamend_doublerareascended_01.dbr` | — |

**Super Filter 光柱控制方案**：
1. **对新掉落物品**：Hook `Item::CreateBeamLoop()`（以及 `Item::CreateBeamEnd()`）。当超级过滤开启且规则为该物品指定了光柱样式（例如某把满足属性阈值的绿色装备要显示紫色或双绿光柱）：
   - **极简安全实现**：临时修改调用前后的判定路径，或直接调用与原版一致的 `ObjectManager::CreateObjectFromFile` + `Entity::Attach` 写入 `Item+0xB78` 并置 `Item+0xB88 = 1`（完全遵循 GDIB 的“谁托管、谁回收”原则，对象归引擎 `ObjectManager` 管理，拾取/销毁时原版 `Item::OnPickup` 与 `OnDestroy` 会自动 `DestroyObjectEx` 清理！）。
   - 若规则明确要求“隐藏光柱”，则跳过创建或在 `ToggleLootBeam` 中强制传 `false`。
2. **对已掉落在地上的物品（热切换规则/开关时）**：
   - Hook `Item::ToggleLootBeam(bool show)`：当 `show == true`、规则要求显示某光柱但 `Item+0xB78 == nullptr`（或光柱样式需要切换）时，动态销毁旧 `m_beamLoop`（若有，调 `Entity::Detach` + `ObjectManager::DestroyObjectEx`）并按新样式创建挂载；当规则关闭光柱时隐藏或销毁。这样**玩家打开面板修改规则或开关超级过滤，地上的装备光柱立即实时响应**。

### 3.4 右上角小地图装备显示（Minimap Icons）

**调用链路**：
1. `Grim Dawn.exe` 每帧调用 `GAME::GameEngine::GetDetailMapData(mem::vector<GAME::MinimapGameNugget>&, const GAME::WorldFrustum&)`（`?GetDetailMapData@GameEngine@GAME@@QEAAXAEAV?$vector@UMinimapGameNugget@GAME@@@mem@@AEBVWorldFrustum@2@@Z`，`0x2D45B0`）。
2. `GetDetailMapData` 通过 `World::GetEntitiesInFrustum(...)` 收集视锥内实体，逐个调用虚函数 `Entity::AppendDetailMapData(outVec)`（虚表 `+0x58`）。
3. `GAME::Item::AppendDetailMapData`（`?AppendDetailMapData@Item@GAME@@UEAAXAEAV?$vector@UMinimapGameNugget@GAME@@@mem@@@Z`，`0x327DA0`）执行：
   - 检查 `Entity::IsVisible()`；
   - 生成物品名称 `GetGameDescription(false, false)`；
   - 优先处理任务目标标记（`sub_428080`）；
   - 按 `GetDropClassification()` 查 `gGameEngine + 0x1B48` 取 `GraphicsTexture* icon`（节点 `+0x110`）；
   - 若 `icon != nullptr` 且 `this->PassLootFilter(ItemIgnore::None)` 为 `true`：构造 `GAME::MinimapGameNugget` 并 `push_back` 到 `outVec`。

**`GAME::MinimapGameNugget` 关键偏移**（由 `0x327EB3..0x327F3A` 反汇编验证）：
- `+0x08`：`uint32_t type = 0x13`（19 = 掉落物品）
- `+0x10`：`std::wstring label`（悬停小地图图标时显示的物品名）
- `+0x50`：`const GAME::GraphicsTexture* icon`（小地图图标贴图）
- `+0x58..+0x78`：`WorldCoords`（物品世界坐标）

**游戏内置可用小地图图标贴图**（均可通过 `GraphicsEngine::LoadTexture` 直接获取或从 `gGameEngine + 0x1B48` 缓存读取）：
- `ui/mapaerial/symbols/mapsymbol_item_epic.tex`（蓝星）
- `ui/mapaerial/symbols/mapsymbol_item_legendary.tex`（紫星）
- `ui/mapaerial/symbols/mapsymbol_item_doublerare.tex`（绿星）
- `ui/mapaerial/symbols/mapsymbol_item_doubleraremonsterinfrequent.tex`（特绿双稀有星）

**Super Filter 小地图控制方案**：
- Hook **`GAME::Item::AppendDetailMapData`**（主虚表槽位 `+0x58`，也是导出函数）：
  - **隐藏场景**：若物品未通过超级过滤或规则禁止小地图显示，直接跳过（不调用原版），避免显示。
  - **强制显示/替换图标场景**（如普通/单绿装备被超级过滤标记为重要装备）：若原版因 `mapNugget == nullptr` 不会添加，我们在 Hook 中临时覆写/或直接按原版 `MinimapGameNugget` 构造逻辑追加一条带目标 `GraphicsTexture*`（如 `mapsymbol_item_legendary.tex` / `mapsymbol_item_doublerare.tex`）的记录即可！
  - *技巧*：也可以在 Hook `AppendDetailMapData` 时，如果规则希望用某个内置品质 `K`（如 `3/4/16/17`）的图标，临时把 `this+0x878` 切为 `K`（并确保不走双稀有分支）、让原版 `AppendDetailMapData` 完整构造并 push `MinimapGameNugget` 后立即还原 `this+0x878`！这样做**完全免去手写 `MinimapGameNugget` 构造/析构与 `mem::vector` 扩容 ABI 的风险**（注：仅当 `GetGameDescription` 颜色无需保留原品质或同步处理时适用；若要保留原品质颜色，则可在调用前读出原 `GetGameDescription`，或仅在 `push_back` 后修正 `outVec.back().icon`！）。

---

## 4. 战利品过滤器 UI 面板与“超级过滤”选项集成方案

### 4.1 原版过滤器面板布局（`records/ui/lootfilter/lootfilter_mastertable.dbr`）

从 `database.arz` 完整提取的原版 UI 布局参数：

| 参数 / 控件 | 值 / 逻辑坐标 | 说明 |
| --- | --- | --- |
| 窗口尺寸 | `1001 × 699`（居中对齐 `Center / Center`） | 逻辑坐标，运行时乘以 `GraphicsEngine::GetUIScaleFactor()` |
| 背景图 | `ui/lootfilter/lootfilter_windowbackgroundimage.tex` | 窗口内偏移 `(0, -34)` |
| 窗口标题 | `tagLootFilterWindowTitle`（“战利品过滤器”） | `x=377, y=4, w=244, h=25` |
| 关闭按钮 | `lootfilter_buttonwindowclose.dbr` | `(980, 10)` |
| 四列 X 缩进 | 第 1 列 `30`，第 2 列 `244`，第 3 列 `488`，第 4 列 `732` | 复选框起始 `y=125`，行距 `36` / `30` |
| 恢复默认按钮 | `lootfilter_resetbutton.dbr`（“恢复默认”） | **`(420, 567)`**（底部中央区域，左右两侧各有宽裕空白！） |
| 复选框贴图 | `ui/mainmenu/buttoncheckboxup.tex` / `down.tex` / `over.tex` / `downover.tex` | 可直接复用为纹理，视觉风格 100% 融入原版 |

### 4.2 零侵入检测面板开关与精准坐标定位（核心技巧）

由于 `Grim Dawn.exe` 代码段受 SteamStub 保护，**严禁 Patch EXE**。通过逆向 `Grim Dawn.exe` 对 `Engine.dll` 的 IAT 导入，我们找到了完全版本稳定、帧级精确的检测与定位方法：

1. **获取背景图标识指针**：
   - 调用 `Engine.dll` 导出的 `GraphicsEngine::LoadTexture("ui/lootfilter/lootfilter_windowbackgroundimage.tex")`（`?LoadTexture@GraphicsEngine@GAME@@QEAAPEBVGraphicsTexture@2@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z`）并调用 `GraphicsTexture::GetTexture()`（`?GetTexture@GraphicsTexture@GAME@@QEBAPEBVRenderTexture@2@XZ`），获得唯一的 `const RenderTexture* g_lootFilterBgTex`。
2. **Hook `Engine.dll` 2D 纹理绘制接口**：
   - `GAME::GraphicsCanvas::RenderRect(const Rect& dst, const Rect& src, const RenderTexture* tex, const Color& col)`
     - 修饰名：`?RenderRect@GraphicsCanvas@GAME@@QEAAXAEBVRect@2@0PEBVRenderTexture@2@AEBVColor@2@@Z`
   - `GAME::GraphicsCanvas::RenderStyledRect(const Rect& dst, const Rect& src, const RenderTexture* tex, const Name& style, const Color& col, float)`
     - 修饰名：`?RenderStyledRect@GraphicsCanvas@GAME@@QEAAXAEBVRect@2@0PEBVRenderTexture@2@AEBVName@2@AEBVColor@2@M@Z`
   - （`GAME::Rect` 经 `GetUIScaledRect` 验证为 `struct Rect { float x, y, w, h; }`。）
3. **帧级同步**：
   - 当上述绘制函数收到 `tex == g_lootFilterBgTex` 时，立即记录：
     - `g_lootFilterPanelOpenFrame = g_currentFrame`
     - `g_lootFilterPanelRect = dst`（已是包含当前分辨率、纵横比与 UI 缩放后的**真实屏幕像素矩形**！）
     - `g_uiScale = GraphicsEngine::GetUIScaleFactor()`（`?GetUIScaleFactor@GraphicsEngine@GAME@@QEBAMXZ`）
4. **在原版过滤器面板内绘制“超级过滤”控件**：
   - 在 D3D11 `Present`（复用 GDIB 成熟的 D3D11 Hook + ImGui + IMM32 中文输入架构）中，仅当 `g_lootFilterPanelOpenFrame == g_currentFrame` 时：
     - 在原版面板底部区域（例如“恢复默认”按钮 `(420, 567)` 左侧 `(60, 575)` 或右侧 `(630, 575)`，按 `g_lootFilterPanelRect` 与 `g_uiScale` 等比换算屏幕坐标）绘制：
       1. **「超级过滤」复选框**（可加载原版 `buttoncheckboxup.tex` / `buttoncheckboxdown.tex` 贴图 + 悬停 Tooltip，视觉与原版浑然一体）
       2. **「规则配置...」按钮**（点击弹出/切换 ImGui 超级过滤规则编辑器窗口）
     - 输入拦截：仅当鼠标悬停在“超级过滤”复选框/按钮（或打开的规则编辑器窗口）上时，在 `WndProc` / `PeekMessageA` / `GetAsyncKeyState` 中吞掉鼠标点击，其余区域 100% 透传给原版战利品过滤器面板！
   - **额外联动**：Hook `Player::SetLootFilterDefaults` 可感知用户点击“恢复默认”，按需决定是否保留超级过滤开关状态。

---

## 5. 超级过滤规则引擎所需的装备数据与属性接口

用户需求中的典型规则：
- 按品质（普通/魔法/稀有/特绿 MI/双绿/特绿双绿/史诗/传奇/套装/飞升）
- 按装备名称（支持中文/英文全称或子串、正则、或底层 `.dbr` 记录名）
- 按属性值阈值（如“火焰伤害 > 80%”、“攻击能力 > 60”、“生命 > 800”、“护甲 > 2000”等）
- 命中后执行动作：显示 / 隐藏 / 指定光柱样式 / 指定小地图图标 / 指定掉落音效

### 5.1 装备基础信息接口（O(1) 极速读取）

| 需求字段 | 导出函数 / 偏移 | 修饰名 / 虚表槽位 | 返回与说明 |
| --- | --- | --- | --- |
| 运行时唯一 ID（用于结果缓存） | `Object::GetObjectId()` (`Engine.dll`) | `?GetObjectId@Object@GAME@@QEBAIXZ` | `uint32_t`，同一地面物品只需评估一次规则 |
| 有效品质 / 基底品质 | `Item::GetItemClassification(bool)` | `?GetItemClassification@Item@GAME@@UEBA?AW4ItemClassification@2@_N@Z` (vt `+0x5B0`) | `true` 含词缀(`+0x878`)，`false` 仅基底(`+0x87C`，`==2` 为 MI) |
| 掉落扩展品质 | `Item::GetDropClassification()` | `?GetDropClassification@Item@GAME@@QEBA?AW4ItemClassification@2@XZ` | 自动识别 `DoubleRare(16)` / `MonsterDoubleRare(17)` |
| 前缀 / 后缀品质 | `Item::GetPrefixClassification()` / `GetSuffixClassification()` | `?GetPrefixClassification@Item@GAME@@QEBA?AW4ItemClassification@2@XZ` / `?GetSuffixClassification@Item@GAME@@QEBA?AW4ItemClassification@2@XZ` | `+0x880` / `+0x884`（`2` 为 Rare 词缀） |
| 是否套装部件 | `ItemEquipment + 0x1458` | 成员指针非空 | `PassLootFilter` `0x327469` 实证 |
| 是否飞升（GDX3） | `ItemEquipment::HasAscendantBonus()` | `?HasAscendantBonus@ItemEquipment@GAME@@UEBA_NXZ` (vt `+0x658`) | `ItemEquipment + 0x1568 != nullptr` |
| 物品等级 / 需求等级 | `Item::GetItemLevel()` / `GetLevelRequirement()` | `?GetItemLevel@Item@GAME@@QEBAIXZ` / `?GetLevelRequirement@Item@GAME@@UEBAIXZ` | `uint32_t` |
| 装备类型 / 武器类型 | `Item::GetItemType()` / `Weapon::GetWeaponType()` | vt `+0x550` / vt `+0x6B0` | 见 2.4 节 `Item_Type` 与 `Weapon_Type` |
| 底层记录路径与词缀 | `Item::GetItemReplicaInfo(ItemReplicaInfo&)` | `?GetItemReplicaInfo@Item@GAME@@UEBAXAEAUItemReplicaInfo@2@@Z` | 返回 `0x190` 字节结构，含 `baseRecord`、`prefixRecord`、`suffixRecord`、`seed`、`ascendant1/2` 等（已由 GDIB `replica.h` 完整验证） |
| 局部化完整显示名 | `Item::GetGameDescription(bool skipColor, bool)` | `?GetGameDescription@Item@GAME@@UEBA?AV?$basic_string@GU?$char_traits@G@std@@V?$allocator@G@2@@std@@_N0@Z` (vt `+0x340`) | **MSVC x64 `sret`**：`RDX = MsvcWString* out`，`R8B = skipColor (1=纯名称)`，`R9B = 0` |

### 5.2 装备数值属性提取接口（100% 语言无关方案 vs Tooltip 兜底）

经进一步核查 `Game.dll` 导出表，**游戏已经把所有核心数值属性封装成了完全语言无关的结构化累加器（Accumulator）接口**，且自动包含基底、前后缀、镶嵌物、附魔与飞升（`ItemEquipment+0x1558/0x1560/0x1568`）的最终随机 Roll 后数值：

1. **首选主通道：纯结构化数值接口（100% 语言无关、免字符串解析、零多语言/彩色补丁干扰）**
   - **角色属性**（生命、生命回复、能量、OA、DA、攻速/施法/移速、三围等）：
     - `ItemEquipment::GetCharAttributes(CharAttributeAccumulator&)`（`0x340250`）
     - 读取：`CharAttributeAccumulator::GetValue(CharAttributeType)`（固定值，`0xCF6E0`）、`GetModifier(CharAttributeType)`（百分比加成，`0xCF770`）
   - **进攻点伤与百分比伤害加成**（火焰/冰冷/闪电/物理/穿刺/毒酸/活力/虚化/混乱/流血、暴击伤害、全伤害等）：
     - `ItemEquipment::GetOffensiveDamageAttributes(CombatAttributeAccumulator&, float)`（`0x340370`）→ `GetMinMaxDamage(...)` / `GetTotalDamageType(...)`
     - `ItemEquipment::GetOffensiveModifierAttributes(CombatAttributeAccumulator&)`（`0x340460`）→ `GetTotalDamageModifierType(Character*, CombatAttributeType, DamageType)`（`0x11A510`）
   - **防御与抗性**（全元素/单一抗性、物抗、控场抗、抗性上限等）：
     - `ItemEquipment::GetDefenseAttributes(CombatAttributeAccumulator&)`（`0x340650`）→ `GetTotalDefenseType(CombatAttributeType)`（`0x11A640`）、`GetTotalDefenseModifierType(CombatAttributeType)`（`0x11A740`）
   - **反击属性**：
     - `ItemEquipment::GetRetaliationAttributes`（`0x3404E0`） / `GetRetaliationModifierAttributes`（`0x3405D0`）
   - **技能属性**（冷却减少 CDR、能量消耗降低等）：
     - `ItemEquipment::GetSkillAttributes(SkillAttributeAccumulator&)`（`0x3402F0`）→ `SkillAttributeAccumulator::GetValue(SkillAttributeType, bool)`（`0x51EA80`）
   - **伤害转化**：
     - `ItemEquipment::GetConversionAttributes(ConversionAttributeAccumulator&)`（`0x3406D0`）→ `GetData()`（`0x17D950`）
   - **物品名称 / 词缀 / 套装（同样 100% 语言无关）**：
     - `Item::GetItemReplicaInfo(ItemReplicaInfo&)` 返回内部 `.dbr` 路径（`baseRecord`、`prefixRecord`、`suffixRecord`、`ascendant1/2`）
     - `ItemEquipment::GetItemSetName()`（`0x344240`）返回套装记录名；`Item::GetItemTextTag()`（`0x328290`）返回基底 Tag。
2. **可选兜底通道：`Item::GetUIDisplayText`（仅用于用户手写自由文本关键字模糊匹配）**
   - 导出修饰名：`?GetUIDisplayText@ItemEquipment@GAME@@UEBAXPEBVCharacter@2@AEAV?$vector@UGameTextLine@GAME@@@mem@@_N@Z`（虚表槽位 `+0x458`）。
   - `GameTextLineW` 结构体大小 `64` 字节（`+0x08` 为 32 字节 `MsvcWString`，遵循 MSVC `_Allocate<16>` / `_Deallocate<16>` 释放约定）。
   - 仅当规则需要匹配未建模的自由文本词条时才按需触发，并与主通道共享 `(objectId, ruleVersion)` 缓存。

### 5.3 完整结构化属性枚举与 Accumulator ABI（v1.3.1.2 实证）

#### (A) Accumulator 结构体尺寸与核心导出符号（`Game.dll`）

| 类名 | `sizeof` | 构造 / 析构 / 关键读取修饰名 |
| --- | ---: | --- |
| `CharAttributeAccumulator` | `0x340` (832 B) | 构造：`??0CharAttributeAccumulator@GAME@@QEAA@XZ`；析构：`??1CharAttributeAccumulator@GAME@@QEAA@XZ`<br>填充：`?GetCharAttributes@ItemEquipment@GAME@@UEBAXAEAVCharAttributeAccumulator@2@@Z`<br>读取：`?GetValue@CharAttributeAccumulator@GAME@@QEBAMW4CharAttributeType@2@@Z`（固定值）、`?GetModifier@CharAttributeAccumulator@GAME@@QEBAMW4CharAttributeType@2@@Z`（百分比）、`?GetMultiplier@CharAttributeAccumulator@GAME@@QEBAMW4CharAttributeType@2@@Z` |
| `CombatAttributeAccumulator` | `0x80` (128 B) | 构造：`??0CombatAttributeAccumulator@GAME@@QEAA@XZ`；析构：`??1CombatAttributeAccumulator@GAME@@UEAA@XZ`<br>填充：`?GetOffensiveDamageAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@M@Z`、`?GetOffensiveModifierAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@@Z`、`?GetDefenseAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@@Z`、`?GetRetaliationAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@M@Z`、`?GetRetaliationModifierAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@@Z`<br>读取：`?GetTotalDamageModifierType@CombatAttributeAccumulator@GAME@@QEAAMPEAVCharacter@2@W4CombatAttributeType@2@W4DamageType@CombatAttribute@2@@Z`、`?GetMinMaxDamage@CombatAttributeAccumulator@GAME@@QEBAXAEAM0W4CombatAttributeType@2@MW4DamageType@CombatAttribute@2@@Z`、`?GetTotalDefenseType@CombatAttributeAccumulator@GAME@@QEAAMW4CombatAttributeType@2@@Z`、`?GetTotalDefenseModifierType@CombatAttributeAccumulator@GAME@@QEAAMW4CombatAttributeType@2@@Z` |
| `SkillAttributeAccumulator` | `0x60` (96 B) | 构造：`??0SkillAttributeAccumulator@GAME@@QEAA@XZ`；析构：`??1SkillAttributeAccumulator@GAME@@UEAA@XZ`<br>填充：`?GetSkillAttributes@ItemEquipment@GAME@@UEBAXAEAVSkillAttributeAccumulator@2@@Z`<br>读取：`?GetValue@SkillAttributeAccumulator@GAME@@QEBAMW4SkillAttributeType@2@_N@Z` |
| `ConversionAttributeAccumulator` | `0x18` (24 B) | 构造：`??0ConversionAttributeAccumulator@GAME@@QEAA@XZ`；析构：`??1ConversionAttributeAccumulator@GAME@@QEAA@XZ`<br>填充：`?GetConversionAttributes@ItemEquipment@GAME@@UEBAXAEAVConversionAttributeAccumulator@2@@Z`<br>读取：`?GetData@ConversionAttributeAccumulator@GAME@@QEAA?AV?$vector@PEAUData@ConversionAttributeAccumulator@GAME@@@mem@@XZ` |
| `WeaponArmor_Shield`（盾牌专属） | — | `?GetShieldBlockChance@WeaponArmor_Shield@GAME@@QEBAMXZ`（格挡几率）、`?GetShieldDefense@WeaponArmor_Shield@GAME@@QEBAMXZ`（格挡值）、`?GetShieldAbsorption@WeaponArmor_Shield@GAME@@QEBAMXZ`（格挡吸收）、`?GetShieldRecoveryTime@WeaponArmor_Shield@GAME@@QEBAHXZ`（格挡恢复） |

#### (B) `GAME::CharAttributeType` 常用枚举（由 `CharAttributeVal/Mod` 构造反汇编验证）

| 值 | 名称 | 对应 DBR 字段 | 中文常见含义 |
| ---: | --- | --- | --- |
| `1` | `Strength` | `characterStrength` / `Modifier` | 体格（Physique） |
| `2` | `Dexterity` | `characterDexterity` / `Modifier` | 狡猾（Cunning） |
| `3` | `Intelligence` | `characterIntelligence` / `Modifier` | 精神（Spirit） |
| `4` | `Life` | `characterLife` / `Modifier` / `MultModifier` | 生命值 / 生命百分比 |
| `5` | `Mana` | `characterMana` / `Modifier` | 能量 / 能量百分比 |
| `6` | `LifeRegen` | `characterLifeRegen` / `Modifier` | 生命回复 / 回复百分比 |
| `7` | `ManaRegen` | `characterManaRegen` / `Modifier` | 能量回复 / 回复百分比 |
| `10` | `Constitution` | `characterConstitution` / `Modifier` | 体质 |
| `11` | `HealIncrease` | `characterHealIncreasePercent` | 治疗效果提高 % |
| `13` | `TotalSpeed` | `characterTotalSpeedModifier` | 全速度 % |
| `14` | `RunSpeed` | `characterRunSpeedModifier` | 移动速度 % |
| `15` | `AttackSpeed` | `characterAttackSpeedModifier` | 攻击速度 % |
| `16` | `SpellCastSpeed` | `characterSpellCastSpeedModifier` | 施法速度 % |
| `18..20` | `Run/Attack/CastSpeedCap` | `character*SpeedMaxModifier` | 移速/攻速/施法速度上限 % |
| `21` / `22` | `OffensiveAbility` / `Mod` | `characterOffensiveAbility` / `Modifier` | 攻击能力（OA）固定值 / 百分比 |
| `23` / `24` | `DefensiveAbility` / `Mod` | `characterDefensiveAbility` / `Modifier` | 防御能力（DA）固定值 / 百分比 |
| `25` | `BlockRecoveryReduction` | `characterDefensiveBlockRecoveryReduction` | 盾牌格挡恢复时间减少 % |
| `26` | `EnergyAbsorption` | `characterEnergyAbsorptionPercent` | 能量吸收 % |
| `27` / `28` | `Dodge` / `DeflectProjectile` | `characterDodgePercent` / `DeflectProjectile` | 躲避近战 / 偏斜投射物 % |
| `53` / `54` | `GlobalReqReduction` / `LevelReqReduction` | `characterGlobalReqReduction` / `LevelReqReduction` | 属性需求 / 等级需求降低 |
| `55` / `56` | `IncreasedExperience` / `Gold` | `characterIncreasedExperience` / `Gold` | 经验获取 / 铁币获取 % |

#### (C) `GAME::CombatAttributeType` 与 `CombatAttribute::DamageType` 完整常用枚举

`CombatAttribute::DamageType`（用于区分直伤与持续伤）：`0 = None`，`1 = Absolute`（直伤/常规伤害与加成），`2 = Duration`（持续伤害 DoT，如燃烧/霜燃/电击/创伤/毒素/活力衰减/流血）。

| 值 | Hex | 名称 | 进攻（Damage / Mod）含义 | 防御（Defense / Mod）含义 |
| ---: | --- | --- | --- | --- |
| `2` | `0x02` | `Physical` | 物理（Abs）/ 创伤（Dur） | 物理抗性 / 抗性上限 |
| `3` | `0x03` | `PierceRatio` | 护甲穿透比例 | — |
| `4` | `0x04` | `Pierce` | 穿刺伤害 | 穿刺抗性 / 上限 |
| `5` | `0x05` | `Cold` | 冰冷（Abs）/ 霜燃（Dur） | 冰冷抗性 / 上限 |
| `6` | `0x06` | `Fire` | 火焰（Abs）/ 燃烧（Dur） | 火焰抗性 / 上限 |
| `7` | `0x07` | `Poison` | 酸性（Abs）/ 毒素（Dur） | 毒酸抗性 / 上限 |
| `8` | `0x08` | `Lightning` | 闪电（Abs）/ 电击（Dur） | 闪电抗性 / 上限 |
| `9` | `0x09` | `Life` | 活力（Abs）/ 活力衰减（Dur） | 活力抗性 / 上限 |
| `10` | `0x0A` | `Chaos` | 混乱伤害 | 混乱抗性 / 上限 |
| `11` | `0x0B` | `Aether` | 虚化伤害 | 虚化抗性 / 上限 |
| `12` | `0x0C` | `ManaBurn` | 能量燃烧 | — |
| `13` | `0x0D` | `Disruption` | 技能打断 | 技能打断抗性 |
| `14` | `0x0E` | `PercentCurrentLife` | 当前生命值百分比削减 | 生命削减抗性 |
| `15` | `0x0F` | `Bleeding` | 流血伤害（Dur） | 流血抗性 / 上限 |
| `16` | `0x10` | `TotalSpeed` | 减速效果 | 减速抗性 |
| `20` / `21` | `0x14`/`0x15` | `LifeLeach` / `ManaLeach` | 生命窃取 / 能量窃取 | 生命/能量窃取抗性 |
| `39` / `40` | `0x27`/`0x28` | `Absorption` / `Protection` | — | 护甲吸收 % / 护甲值 |
| `42..46` | `0x2A..0x2E` | `Stun / Sleep / Trap / Freeze / Petrify` | 晕眩/睡眠/诱捕/冰冻/石化 | 对应控场抗性 |
| `48` | `0x30` | `Knockdown` | 击倒 | 击倒抗性 |
| `51..54` | `0x33..0x36` | `Convert / Fear / Confusion / CrowdControl` | 转化/恐惧/混乱 | 对应抗性 |
| `55` / `56` | `0x37`/`0x38` | `BlockModifier` / `BlockAmountModifier` | — | 格挡几率 / 格挡伤害提升 % |
| `57` | `0x39` | `Reflect` | 伤害反弹 | 反弹伤害抗性（`63 = 0x3F` 百分比） |
| `58` | `0x3A` | `Elemental` | 元素伤害（火/冰/电共用） | 元素抗性 / 元素抗性上限 |
| `59` | `0x3B` | `CritDamage` | 暴击伤害 % | — |
| `60` | `0x3C` | `AllResistance` / `AllDamage` | 全伤害 % | 全抗性 |
| `64` / `65` | `0x40`/`0x41` | `All` / `CrowdControl` | 全类型 | 群体控制抗性 |

#### (D) `GAME::SkillAttributeType` 完整枚举

| 值 | 名称 | 对应 DBR 字段 | 中文含义 |
| ---: | --- | --- | --- |
| `1` | `CooldownReduction` | `skillCooldownReduction` / `Modifier` | 技能冷却时间减少（CDR）% |
| `2` | `ManaCostReduction` | `skillManaCostReduction` / `Modifier` | 技能能量消耗降低 % |
| `3` | `ProjectileSpeedModifier` | `skillProjectileSpeedModifier` | 投射物速度 % |
| `4` | `ComboChargeSpendReduction` | `skillComboChargeSpendReduction` | 连击充能消耗降低（GDX3） |

#### (E) 光柱对象创建与卸载关键 `Engine.dll` 导出符号

| 功能 | MSVC 修饰名（`Engine.dll`） | 调用要点 |
| --- | --- | --- |
| 创建特效实体 | `?CreateObjectFromFile@ObjectManager@GAME@@QEAAPEAVObject@2@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@I_N@Z` | 传 `(om, dbrPath, 0, true)`；校验 RTTI 为 `EffectEntity::classInfo` |
| 延迟销毁对象 | `?DestroyObjectEx@ObjectManager@GAME@@QEAAXPEAVObject@2@PEBDH@Z` | 传 `(om, beamObj, nullptr, 0)`，遵循“谁托管、谁回收” |
| 挂载子实体 | `?Attach@Entity@GAME@@UEAAXPEAV12@AEBVCoords@2@AEBVName@2@_N333@Z` | Item 虚表 `+0x168`，同 `CreateBeamLoop` `0x3243AA` |
| 卸载子实体 | `?Detach@Actor@GAME@@UEAAXPEAVEntity@2@@Z` | Item 虚表 `+0x3A0`，销毁 `Item+0xB78` 前必须先 `Detach` |
| 可见性开关 | `?SetVisibility@Entity@GAME@@UEAAX_N@Z` | EffectEntity 虚表 `+0x1F8` |

### 5.4 “外置规则编辑器 + 规范 ID 规则文件”跨语言架构

借助上述结构化接口，**外置桌面 GUI 工具作为“人话 ↔ 规范 ID 编译器”**，不需要在运行时与游戏通信做文本翻译：
- **外置工具侧（人话 ↔ 规范 ID）**：离线读取游戏目录的 `database.arz` / `gdx1~3.arz` 与 `Text_ZH.arc` / `Text_EN.arc`（及 `localization/` 汉化包），建立全量「中英文名称/词缀/属性 ↔ 内部 DBR 路径 & 枚举 ID」索引；玩家用任意语言搜索装备和属性配置规则，导出为只含 **规范 ID（DBR 路径 + 枚举 ID + 阈值）** 的规则文件（JSON）。
- **游戏内 DLL 侧（纯数值/ID 极速判定 + 热重载）**：监听规则文件变更并自动重载；运行时完全只比对 DBR 路径、枚举 ID 和 `Accumulator` 返回的 `float` 数值，**彻底无视游戏语言切换、第三方汉化补丁与彩色文本（Rainbow Filter）影响**。原版战利品过滤器面板内只需嵌入轻量级的「超级过滤」开关与方案切换即可。

---

## 6. 关键 ABI 与安全注意事项（借鉴 GDIB 实战经验）

1. **禁止硬编码 RVA 作为运行时入口**：所有 `Game.dll` / `Engine.dll` 函数全部通过 `GetProcAddress` 解析 MSVC 修饰名；启动预检校验模块文件大小与 PE `TimeDateStamp`。
2. **MSVC x64 `sret` 约定**：返回 `std::string` / `std::wstring` / `GAME::Color` / `GAME::Rect` 等非平凡或 >8B 对象的成员函数，`RCX = this`，`RDX = 隐式 sret 输出指针`，显式参数从 `R8` 开始。
3. **MSVC `std::string` / `std::wstring` SSO 判定**：必须按 `cap < 16`（char）或 `cap < 8`（wchar_t）判断内联缓冲，禁止用 `size` 判断。
4. **共享堆与对象生命周期**：
   - `GetUIDisplayText` 写入的 `mem::vector<GameTextLineW>` 与 `MsvcWString` 须使用匹配 MSVC `_Deallocate<16>` 的释放函数回收；
   - 自定义光柱通过 `ObjectManager::CreateObjectFromFile` 创建并挂到 `Item+0xB78`，清理时只允许调用 `Entity::Detach` + `ObjectManager::DestroyObjectEx(om, obj, nullptr, 0)`，严禁直接调用析构或 `delete`。
5. **线程安全**：所有 `Game.dll` / `Engine.dll` 调用与缓存更新限制在游戏主线程（`GameEngine::Update` / Hook 回调中）；D3D11 `Present` 渲染线程仅读写原子开关与加锁/快照后的规则配置。
6. **加载与渲染安全**：采用 `x64/dinput8.dll` 代理（与 GDIB 的 `x64/winmm.dll` 正交共存）+ 延迟初始化 + 后缓冲身份校验 + `ResizeBuffers` 清理 + IMM32 底部自绘候选栏方案，确保独占全屏与窗口模式均稳定无花屏、中文输入无死锁。

---

## 7. 推荐开发实施顺序

1. **阶段 1（底层骨架与符号预检）**：搭建 `dinput8.dll` 代理 + `GDSuperFilter.dll`（借鉴 GDIB 的 `proxy/` 与 `symbols.cpp` 设计），完成核心导出符号解析与模块指纹预检。
2. **阶段 2（核心 Hook 验证）**：Hook `Item::PassLootFilter`、`Item::CreateBeamLoop`、`Item::CreateBeamEnd`、`Item::ToggleLootBeam`、`Item::AppendDetailMapData`，先用静态配置文件验证过滤隐藏/显示、自定义光柱与小地图星标。
3. **阶段 3（规则引擎与属性解析）**：实现名称匹配、品质/特绿/双绿/套装/飞升判定、基于 `GetUIDisplayText` 的数值属性提取与 `(objectId, ruleVersion)` 缓存。
4. **阶段 4（面板集成与规则编辑器）**：Hook `GraphicsCanvas::RenderRect` / `RenderStyledRect` 追踪原版战利品过滤器窗口，在面板底部无缝嵌入「超级过滤」开关与「规则配置」按钮，并搭建 ImGui 规则编辑器（含 IMM32 中文输入）。
