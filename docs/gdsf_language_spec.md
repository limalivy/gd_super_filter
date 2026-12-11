# GDSF 规则脚本语言 (`.gdsf`) 与虚拟 `item` Map / `.sfbin` v3 规范

## 1. 设计目标

1. **极短可读、适合 IM 聊天直发**：单条常规规则 70~300 字符，直接复制即可发 QQ / 微信 / Discord。
2. **跨语言绝对稳定、Git Diff 友好**：
   - 底材、套装、技能、专精使用规范化短 DBR 路径；
   - 合并前后缀使用 ARZ 原生 `ItemNameTag`（如 `tagPrefixB017`、`tagSuffixA060`），不依赖中英文翻译，彻底消除同名异义词缀冲突；
   - 不附带随客户端语言变化的自动注释；
   - 所有 `precision` 精准规则严格按完整规范化底材 DBR 字符串（`Ordinal` 升序）排列，通用规则保留用户优先级顺序。
3. **规则作者追踪**：每条规则至多 1 个 `@author("...")`；桌面端可设置作者名，修改规则名/备注/逻辑时自动新增或替换作者名（未设作者名时保留原作者；仅勾选开关或调整顺序不覆盖原作者）。
4. **虚拟只读 `item` Map 抽象**：
   - 语言层通过 `item["key"]` 或等价点号语法 `item.key` 统一访问装备属性；
   - 编译层（收敛于 `GDSuperFilter.dll` 的 `runtime_schema` + `gdsf_typechecker`）通过单一事实来源静态校验 Key 与类型，高频属性静态降级为原生字节码，扩展属性走 `LOAD_PROP_HASH`；
   - C++ 运行时采用全局静态只读表 `KeyHash -> PropBinding { getterFnPtr, a, b, c }` 按需懒加载执行，零堆分配、零冗余计算。
5. **精准规则严格 O(1) 直达 + 通用规则线性遍历**：
   - `.sfbin` v3 内置 `PrecisionTableSection`，加载期构建 `baseRecordHash -> entryPc` 哈希表；
   - 评估掉落装备时：先 O(1) 查找精准规则执行；若命中某分支输出动作则立即短路终止；若未命中任何分支（无 `else`）则自动回落至通用规则段顺序遍历；最后回落至 `fallback`。

---

## 2. `.gdsf` EBNF 语法规范 (v3)

```ebnf
file            = [ profile_decl ] { rule_decl } EOF ;

profile_decl    = "profile" STRING "{" { profile_field } "}" ;
profile_field   = "fallback" ":" ("vanilla" | "show" | "hide")
                | "desc" ":" STRING ;

rule_decl       = [ "disabled" ] ( precision_decl | general_decl ) ;
precision_decl  = "precision" STRING "@base" "(" STRING ")" { rule_attr } block ;
general_decl    = "rule" STRING { rule_attr } block ;

rule_attr       = "@author" "(" STRING ")"
                | "@comment" "(" STRING ")" ;

block           = "{" { let_decl | stmt } "}" ;
let_decl        = "let" IDENT "(" IDENT ")" "=" expr ;
stmt            = if_stmt | action_stmt ;

if_stmt         = "if" expr block { "else" "if" expr block } [ "else" block ] ;

action_stmt     = ("show" | "hide" | "vanilla") "(" [ action_arg { "," action_arg } ] ")" ;
action_arg      = ("beam" | "map" | "sound" | "color") ":" (IDENT | NUMBER) ;

expr            = or_expr ;
or_expr         = and_expr { "||" and_expr } ;
and_expr        = cmp_expr { "&&" cmp_expr } ;
cmp_expr        = add_expr [ ("==" | "!=" | ">=" | ">" | "<=" | "<") add_expr
                           | "in" list_expr ] ;
add_expr        = mul_expr { ("+" | "-") mul_expr } ;
mul_expr        = unary_expr { ("*" | "/") unary_expr } ;
unary_expr      = ("!" | "-") unary_expr | primary ;

primary         = "(" expr ")"
                | "true" | "false" | NUMBER | STRING
                | item_access
                | record_ref
                | agg_call
                | let_call
                | builtin_call
                | ext_call ;

item_access     = IDENT "[" STRING "]"
                | IDENT "." IDENT { "." IDENT } ;  /* item 为当前装备，lambda 参数 e/x 为集合元素 */

agg_call        = ("all_of" | "any_of" | "count_of" | "sum_of" | "max_of" | "min_of")
                  "(" ext_call "," (IDENT "=>" expr | IDENT) [ "," "default" ":" expr ] ")" ;
let_call        = IDENT "(" IDENT ")" ;

record_ref      = ("prefix" | "suffix" | "set" | "mastery" | "skill" | "ascendant") "(" STRING ")" ;
list_expr       = "[" [ primary { "," primary } ] "]" | record_ref ;

builtin_call    = ("min" | "max") "(" expr "," expr ")"
                | ("mastery" | "skill" | "has_skill_mod") "(" (STRING | list_expr) ")"
                | "ext_ready" "(" STRING ")" ;

ext_call        = "ext" "." IDENT "." IDENT "(" [ expr { "," expr } ] ")" ;
```

### 统一数值、Kleene 三值 `Unknown` 传播与容差语义
- 用户层与 VM 内部统一采用唯一数值类型 **`number`**（IEEE-754 64 位 `double`，无损覆盖全部 `int32` 与 ±9×10¹⁵ 整数）；词法支持十进制与科学计数法（如 `1e-5`、`5E-10`），格式化仅对精确整数输出整数形式，非整数按 IEEE-754 最短无损往返格式输出；
- 算术格式化对 `+`/`-`/`*`/`/` 均严格保留右子树同级括号（如 `0.125 + (2e15 - 2e15)`），保证浮点结合分组无损往返；
- 混合容差相等：$\text{almostEq}(a, b) \iff |a - b| \le 10^{-12} \cdot \max(1.0, |a|, |b|)$，既可消除 `0.1 + 0.2 == 0.3` 等浮点误差，又能保证全部 32 位整数精确可区分（如 `1000000000 != 1000000001`）；
- 全序自洽比较：`==`、`!=`、`>=`、`<=`、`>`、`<` 全部基于 `almostEq` 保持严格互斥与互补；
- **Kleene 三值 `Unknown` 安全传播**：
  - 除零（$|b| \le 10^{-12}$）、`NaN/Inf`、缺失外部插件、超出 ABI 窄化范围或聚合超限截断一律产生 `Unknown`；
  - 任意一侧为 `Unknown` 的比较（`==`/`!=`/`>`/`>=`/`<`/`<=`）返回 `Unknown`（而非 `false`）；
  - `!Unknown` 返回 `Unknown`；`Unknown || false` 经 `OR_MERGE` 返回 `Unknown`；`Unknown || true` 返回 `true`；`false && Unknown` 短路返回 `false`；`Unknown && X` 短路返回 `Unknown`；
  - 仅在 `if` 分支跳转（`JMP_IF_FALSE_POP`）处将 `Unknown` 按保守假处理（不进入该分支），彻底杜绝 `!(1 / 0 > 0)` 或 `!(ext.foo() > 5)` 误触发 `hide()`；
- `CALL_EXT` / `AGG_EXT` 边界实参校验：若任意实参为 `Unknown`，直接跳过外部调用并返回 `Unknown`；`number(double)` 窄化为外部插件声明的 `int32` 时先四舍五入并校验位于 `[INT32_MIN, INT32_MAX]`，窄化为 `float32` 时校验有限且 `|x| <= FLT_MAX`，越界时拒绝调用插件并返回 `Unknown`；
- 显式 `vanilla()` 动作会无条件写入 `VISIBILITY = VANILLA(0)`，明确覆盖方案级 `fallback: show / hide`。

### 受限高阶聚合与无递归 `let` 公式约束
1. `let score(e) = expr` 仅允许纯计算无副作用表达式，禁止递归调用；在编译期按参展开并支持在聚合回调中同时引用 `item` 与当前遍历元素 `x`。
2. 聚合原语 `all_of` / `any_of` / `count_of` / `sum_of` / `max_of` / `min_of` 禁止嵌套聚合；单次聚合硬上限 **4096** 项，单次装备评估跨所有聚合累计总预算 **8192** 步，100% 必然终止；若在未发生决定性短路前触发任一上限截断（如第 4097 项到达），结果降级为 **`Unknown`**，严禁把部分扫描结果伪装为全量结论。
3. 聚合回调若产生 `Unknown`，结果降级为 `Unknown`。
4. 空集合语义：`all_of` → `true`、`any_of` → `false`、`count_of` → `0`、`sum_of` → `0`、`max_of`/`min_of` → 若提供 `default:` 返回默认值，否则返回 `Unknown`。
5. 外部集合函数在清单中声明为 `returnType: "collection"`，严禁作为标量直接调用，也严禁将非 `collection` 函数传入聚合原语。

### 语义约束
1. 禁止 `@base` 出现在 `rule`（通用规则）或任何条件表达式内部。
2. 同一方案中 `precision` 规则的规范化 `@base` DBR 必须全局唯一。
3. 精准规则写出 `.gdsf` 时，统一排在 `rule` 之前，且按规范化完整 DBR（`Ordinal` 升序）严格排序。
4. 枚举属性（`item.class`、`item.drop_class`、`item.item_type`、`item.weapon_type`）优先使用语义关键字（如 `legendary`、`epic`、`mi_double_rare`、`amulet`、`shield`），同时向后兼容旧版冻结规范数字并在格式化时自动归一化为语义关键字。
5. 词法分析器对 IM 复制粘贴做无损容错：自动忽略零宽字符（`\u200B`/`\uFEFF`）、自动剥离外层 Markdown 代码围栏 `` ```...``` ``、将全角引号 `“”` 规范化为 `"`。

---

## 3. 虚拟 `item` Map 注册表规范 (`StatRegistry`)

所有装备只读属性统一挂在 `item` 命名空间下，`item.a.b` 与 `item["a.b"]` 完全等价：

| 分类 | 规范 Key 示例 | 值类型 | 底层绑定 |
| :--- | :--- | :---: | :--- |
| 基础元数据 | `class`, `drop_class`, `item_type`, `weapon_type`, `level`, `req_level` | `int32` | `LOAD_CLASS` .. `LOAD_REQ_LEVEL` |
| 装备标记 | `flag.mi`, `flag.double_rare`, `flag.mi_dr`, `flag.set`, `flag.ascended`, `flag.pet_bonus`, `flag.my_mastery`, `flag.other_mastery`, `flag.2h_melee`, `flag.retaliation` | `bool` | `HAS_FLAG(0..9)` |
| 记录匹配目标 | `prefix`, `suffix`, `set`, `ascendant`（配合 `==` 或 `in [...]`） | `record` | `MATCH_RECORD_SET(1..4)` |
| 角色基础属性 | `oa`, `oa_pct`, `da`, `da_pct`, `hp`, `hp_pct`, `energy`, `energy_pct`, `atk_spd`, `cast_spd`, `move_spd`, `tot_spd`, `armor`, `armor_pct`, `physique`, `cunning`, `spirit`, `life_regen`, `energy_regen`, `dodge`, `deflect`, `block_chance`, `block_dmg`, `block_recovery` | `float32` | `LOAD_CHAR_STAT` / `LOAD_SHIELD_STAT` |
| 角色技能面板 | `cdr`, `skill_mana_cost`, `skill_energy_cap`, `energy_cost_red` | `float32` | `LOAD_SKILL_STAT(1..4)` |
| 角色有效抗性 | `res.phys`, `res.pierce`, `res.fire`, `res.cold`, `res.lightning`, `res.poison`, `res.bleed`, `res.vit`, `res.aether`, `res.chaos`, `res.stun`, `res.slow`, `res.freeze`, `res.petrify`, `res.trap`, `res.disrupt`, `res.life_leech`, `res_dur.*` | `float32` | `LOAD_COMBAT_STAT(8/12, type, 1/2)` |
| 角色最大抗性 | `res_max.phys` .. `res_max.chaos` | `float32` | `LOAD_COMBAT_STAT(10, type, 1)` |
| 角色伤害加成 | `dmg.all`, `dmg.phys`, `dmg.fire`, `dmg.cold`, `dmg.lightning`, `dmg.poison`, `dmg.pierce`, `dmg.bleed`, `dmg.vit`, `dmg.aether`, `dmg.chaos`, `dmg.crit`, `dmg.retal_all`, `dmg.lifesteal`, `dmg.oa_shred`, `dmg.da_shred`, `dmg.rr_flat`, `dmg.rr_pct`, `dmg_dur.*`, `racial_dmg.*` | `float32` | `LOAD_COMBAT_STAT(2/9/6/11, type, 1/2)` / `LOAD_RACIAL_DMG` |
| 宠物加成属性 | `pet.dmg_all`, `pet.crit`, `pet.hp`, `pet.hp_pct`, `pet.oa`, `pet.oa_pct`, `pet.da`, `pet.da_pct`, `pet.atk_spd`, `pet.cast_spd`, `pet.move_spd`, `pet.tot_spd`, `pet.res.fire` .. `pet.res.chaos`, `pet.res_max.fire` .. `pet.res_max.chaos`, `pet.retal_all` | `float32` | `LOAD_PET_CHAR_STAT` / `LOAD_PET_COMBAT_STAT` |
| 伤害转化 | `conv.<from>_to_<to>`, `pet.conv.<from>_to_<to>` | `float32` | `LOAD_CONVERSION(0/1, from, to)` |
| 全技能加成 | `skills.all` | `int32` | `LOAD_SKILL_AUGMENT(0)` |
| 万能底层直通键 | `char:<attr>:<mode>`, `combat:<domain>:<type>:<dmg>`, `skill_stat:<type>:<isMod>`, `shield:<field>`, `pet.char:<attr>:<mode>`, `pet.combat:<domain>:<type>:<dmg>`, `conv:<from>:<to>`, `pet.conv:<from>:<to>` | `float32` | 覆盖全部 57+66 引擎枚举，零遗漏 |
| 未来扩展动态键 | 任意注册至 C++ `PropTable` 的 `item["<key>"]` | 动态 | `LOAD_PROP_HASH(fnv1a64(key))` |

---

## 4. `.sfbin` v3 二进制格式

- `SfbinHeader` 为 **96 字节**（`formatVersion = 3`, `vmSpecVersion = 3`）：
  - `precisionTableOff` / `precisionTableSize`（精准 O(1) 直达表）
  - `generalEntryPc` / `generalEndPc`（精准段 `[0, generalEntryPc)`、通用段 `[generalEntryPc, generalEndPc)`、Lambda 段 `[generalEndPc, bytecodeSize)`）
  - `lambdaTableOff` / `lambdaTableSize`（Lambda 无环子切片索引表）
- 新增核心 Opcode：
  - `PUSH_NUM = 6`（`f64` 8 字节，统一 `number` 常量）
  - `SELECT_CTX = 7`（`u8 slot`：`0=当前装备 item`，`1=集合遍历元素 x`，仅 Lambda 内允许 `slot=1`）
  - `LOAD_PROP_HASH = 36`（`u64 keyHash`，虚拟 Map 函数指针按需分发）
  - `MUL_F = 37`、`DIV_F = 38`、`NEG_F = 39`（完整四则与一元取负，除零返回 `Unknown`）
  - `OR_MERGE = 49`（Kleene 三值逻辑合并 `lhs || rhs`，在保留短路求值的前提下防止 `Unknown || false` 退化为 `false`）
  - `AGG_EXT = 62`（`u16 extSlot, u8 argc, u8 aggOp, u16 lambdaId, u8 hasDefault`，受限高阶集合聚合，单次上限 4096 项 / 单次评估总预算 8192 步，超限截断返回 `Unknown`）
  - `END_PRECISION = 72`（精准规则无分支命中时回落至通用规则段）
