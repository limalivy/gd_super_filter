# Grim Dawn v1.3.1.2 全量装备属性体系逆向与规则设计分析报告

> 本文件记录 Grim Dawn v1.3.1.2 (x64) 装备属性与引擎枚举实证结果，作为属性定义与游戏版本升级枚举桥接核对的基准参考。
> 实证来源：`Grim Dawn v1.3.1.2 (x64)` `Game.dll` 反汇编 + `Base + GDX1~3` 全量 ARZ（401 个玩家属性字段、1,015 份 `*petbonus*.dbr` / 104 个宠物属性字段）。

## 核心实证结论速查

1. **精确枚举修正（原 `StatCatalog.cs` 存在严重错位，必须按以下 `Game.dll` 实证值修正）**：
   - `ItemClassification` (`GetStringAsEnum<ItemClassification>` 实证)：`0=Common, 1=Magical, 2=Rare, 3=Epic, 4=Legendary, 5=Broken, 6=Potion, 8=Relic(镶嵌物), 9=Quest(任务品), 10=Artifact(遗物), 11=ArtifactFormula(设计图), 13=Lore(笔记), 16=DoubleRare, 17=MIDoubleRare`。本过滤器严格仅作用于 `GAME::ItemEquipment`（装备），运行期 RTTI 拦截非装备且 UI 枚举仅保留装备品质 `0,1,2,3,4,16,17`（特绿 MI 通过 `item.flag.mi` 判定）。
   - `CharAttributeType`: `1=体格, 2=灵巧, 3=精神, 4=生命, 5=能量, 6=回血, 7=回蓝, 10=体质(Val/Mod), 11=治疗提升%(Mod), 13=总速%(Mod), 14=移速%(Mod), 15=攻速%(Mod), 16=施法%(Mod), 17=武器基础攻速(Val), 18..20=移/攻/施上限%(Mod), 21=OA(Val), 22=OA%(Val!), 23=DA(Val), 24=DA%(Val!), 25=格挡恢复缩减%(Val), 26=吸能%(Val), 27=闪避近战%(Val), 28=偏转投射物%(Val), 29..52=各部位需求降低(29武器体格/32近战体格/33近战灵巧/34近战精神/36远程灵巧/47护甲体格), 53=全局需求降低(Val), 54=等级需求降低(Val), 55=经验%(Val), 56=铁币%(Val), 57=光照半径%(Val)`。
   - `CombatAttributeType`: `1=基础物理, 2=物理(Dur=内伤), 3=穿甲比, 4=穿刺, 5=冰冷(Dur=霜燃), 6=火焰(Dur=燃烧), 7=酸(Dur=毒), 8=闪电(Dur=触电), 9=活力(Dur=活力衰减), 10=混乱, 11=虚化, 12=能量燃烧, 13=技能打断, 14=生命削减, 15=流血(Dur), 16=减速总速/减速抗性, 17=减速攻速, 19=减速移速, 20=生命偷取ADCTH, 21=能量汲取, 22=降OA, 23=降DA, 25=降护甲, 26=目标失误, 28=降敌伤%, 30=降敌物伤%, 32=百分比降全抗, 33=固定降全抗, 34=百分比降物抗, 38=装备护甲值(BaseProtection+BonusProtection，实证自 CombatAttributeDefense_AbsorptionProtection::GetType()), 39=护甲吸收%, 40=护甲%, 42=晕眩, 43=睡眠, 44=禁锢, 45=冰冻, 46=石化, 51=策反免疫抗性, 53=混乱控制, 54=全控抗, 55=格挡率加成%, 56=格挡值加成%, 57=伤害反射, 58=元素伤/元素抗, 59=暴击伤害%, 60=总伤害%/全抗%/总反伤%, 63=反射减免%, 64=全抗上限%`。
   - `CombatAttribute::DamageType`: `1=Abs(直伤), 2=Dur(持续DoT)`；`CombatDomain`: 新增 `11=OFFENSE_DUR_MOD`（DoT 持续时间加成%，`GetTotalDurationModifierType`）与 `12=DEFENSE_DUR`（缩短所受 DoT 持续时间%，`GetDefense` 向量 `durOut`）。
   - `RacialBonus`（`ItemEquipment + 0x1388`, `mem::vector<RacialBonus*>`）：全量 ARZ + `Game.dll` 实证显示，**种族歧视伤害 (`racialBonusPercentDamage`)** 在 150 条随机词缀中随机生成（已补全 `racial_dmg.*`，覆盖 9 个活跃装备种族 + `any`）；**对特定种族减伤 (`racialBonusPercentDefense`)** 在随机词缀中 0 次出现且 `RacialBonus` 无任何 `AddJitter` 方法，属纯固定底材属性，按设计原则忽略。
   - `SkillAttributeType`: `1=冷却缩减CDR%, 2=能量消耗缩减%, 3=投射物速度%, 4=连击充能消耗缩减%`。
   - `Item_Type`: `1=头, 2=项链, 3=胸, 4=腿, 5=鞋, 6=戒指, 7=手, 8=副手/盾父类, 9=武器父类, 11=遗物, 12=图纸, 13=腰带, 14=护肩, 15=勋章, 16=镶嵌物`。
   - `Weapon_Type`: `2=单手斧, 3=单手剑, 4=单手锤, 5=匕首, 6=权杖, 7=长矛, 8=双手远程, 9=法杖, 11=盾牌, 12=法师副手, 13=单手手枪, 15=双手斧, 16=双手剑, 17=双手锤, 18=双手矛`。
2. **宠物加成 (`PetBonus`) 原生结构**：
   - `ItemEquipment + 0x13A0` (`begin`) .. `+0x13A8` (`end`) 为 `mem::vector<PetBonus*>`；
   - 每个 `PetBonus* pb` (`0x608` 字节) 在 `pb + 0x28` 内嵌 `AttributeSet`，其虚表 `+0x20/+0x28/+0x30/+0x38/+0x40/+0x48/+0x50/+0x58` 依次对应 `Char / Skill / OffDmg / OffMod / RetalDmg / RetalMod / Defense / Conversion` 8 大累加器接口，可 100% 跨语言复用原生 Accumulator 读取全部 104 项真实宠物属性。
3. **抗性上限 (`DefenseCap`)**：
   - 存放于 `CombatAttributeAccumulator::GetDefenseMod()` 中，通过 `vtable == ??_7CombatAttributeDefenseCap@GAME@@6B@` + `vtable[+0x78]` (`GetMinMaxValues`) 精确累加。
4. **伤害转化 (`Conversion`)**：
   - 玩家装备调用 `ItemEquipment::GetConversionAttributes(ConversionAttributeAccumulator&)` + `GetData()`，宠物加成调用 `pb + 0x28` 的 `vt[+0x58]`。
5. **技能/专精等级加成 (`+All / +Mastery / +Skill`)**：
   - 位于 `ItemEquipment + 0x1468` (`ItemSkillAugment`) 与 `+0x1528` (`ItemSkillModifiers`)，已接入原生查询（`skills.all`、`mastery(...)`、`skill(...)`、`has_skill_mod(...)`）。
