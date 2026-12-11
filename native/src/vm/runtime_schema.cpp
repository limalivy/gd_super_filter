#include "vm/runtime_schema.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>
#include <unordered_map>

#include "vm/mini_json.h"
#include "vm/sfbin_format.h"

namespace gdsf {
namespace vm {

std::string jsonEscapeUtf8(const char* s) {
    if (!s) return {};
    std::string out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        const unsigned char c = *p;
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

namespace {

const char* valTypeName(uint32_t t) {
    switch (t) {
        case GDSF_VAL_BOOL:       return "bool";
        case GDSF_VAL_INT32:      return "int32";
        case GDSF_VAL_FLOAT32:    return "float32";
        case GDSF_VAL_STRING:     return "string";
        case GDSF_VAL_FLOAT64:    return "number";
        case GDSF_VAL_COLLECTION: return "collection";
        default:                  return "number";
    }
}

const char* bindingKindName(PropBindingKind k) {
    switch (k) {
        case PropBindingKind::ITEM_CLASS:  return "item_class";
        case PropBindingKind::DROP_CLASS:  return "drop_class";
        case PropBindingKind::ITEM_TYPE:   return "item_type";
        case PropBindingKind::WEAPON_TYPE: return "weapon_type";
        case PropBindingKind::ITEM_LEVEL:  return "item_level";
        case PropBindingKind::REQ_LEVEL:   return "req_level";
        case PropBindingKind::FLAG:        return "has_flag";
        case PropBindingKind::CHAR_STAT:   return "char_stat";
        case PropBindingKind::COMBAT_STAT: return "combat_stat";
        case PropBindingKind::SKILL_STAT:  return "skill_stat";
        case PropBindingKind::SHIELD_STAT: return "shield_stat";
        case PropBindingKind::PET_CHAR:    return "pet_char_stat";
        case PropBindingKind::PET_COMBAT:  return "pet_combat_stat";
        case PropBindingKind::CONVERSION:  return "conversion";
        case PropBindingKind::ALL_SKILLS:  return "all_skills";
        case PropBindingKind::RACIAL_DMG:  return "racial_dmg";
    }
    return "unknown";
}

struct EnumOpt {
    const char* value;
    const char* labelZh;
    const char* labelEn;
    const char* keyword;  // 可选：.gdsf 关键字（如 beam/minimap/sound/visibility）
};

void appendEnumArray(std::ostringstream& oss, const char* name, const EnumOpt* opts, size_t count, bool first) {
    if (!first) oss << ",\n";
    oss << "    \"" << name << "\": [\n";
    for (size_t i = 0; i < count; ++i) {
        oss << "      {\"value\": \"" << jsonEscapeUtf8(opts[i].value)
            << "\", \"labelZh\": \"" << jsonEscapeUtf8(opts[i].labelZh)
            << "\", \"labelEn\": \"" << jsonEscapeUtf8(opts[i].labelEn) << "\"";
        if (opts[i].keyword && opts[i].keyword[0] != '\0') {
            oss << ", \"keyword\": \"" << jsonEscapeUtf8(opts[i].keyword) << "\"";
        }
        oss << "}" << (i + 1 < count ? "," : "") << "\n";
    }
    oss << "    ]";
}

}  // namespace

const std::vector<PropDescriptor>& getBuiltinPropDescriptors() {
    static const std::vector<PropDescriptor> props = []() {
        std::vector<PropDescriptor> v;
        v.reserve(400);

        auto add = [&](std::string key, std::string valType, PropBindingKind bk,
                       uint32_t a, uint32_t b, uint32_t c,
                       std::string zh, std::string en, std::string grp, std::string enumRef = "") {
            v.push_back(PropDescriptor{
                std::move(key), std::move(valType), bk, a, b, c,
                std::move(zh), std::move(en), std::move(grp), std::move(enumRef)
            });
        };

        // 1. 基础元数据
        add("class",       "number", PropBindingKind::ITEM_CLASS,  0, 0, 0, "装备品质",     "Item Classification", "meta", "quality");
        add("drop_class",  "number", PropBindingKind::DROP_CLASS,  0, 0, 0, "掉落品质",     "Drop Classification", "meta", "quality");
        add("item_type",   "number", PropBindingKind::ITEM_TYPE,   0, 0, 0, "装备部位",     "Item Type",           "meta", "item_type");
        add("weapon_type", "number", PropBindingKind::WEAPON_TYPE, 0, 0, 0, "武器类型",     "Weapon Type",         "meta", "weapon_type");
        add("level",       "number", PropBindingKind::ITEM_LEVEL,  0, 0, 0, "物品等级",     "Item Level",          "meta");
        add("req_level",   "number", PropBindingKind::REQ_LEVEL,   0, 0, 0, "需求等级",     "Required Level",      "meta");

        // 2. 装备布尔标记 (ItemFlag 0..9)
        add("flag.mi",            "bool", PropBindingKind::FLAG, 0, 0, 0, "是特绿 (MI)",             "Is MI",             "flag", "flag");
        add("flag.double_rare",   "bool", PropBindingKind::FLAG, 1, 0, 0, "是双绿 (双稀有词缀)",      "Is Double Rare",    "flag", "flag");
        add("flag.mi_dr",         "bool", PropBindingKind::FLAG, 2, 0, 0, "是特绿双绿 (MI DR)",       "Is MI Double Rare", "flag", "flag");
        add("flag.set",           "bool", PropBindingKind::FLAG, 3, 0, 0, "是套装部件",               "Is Set Item",       "flag", "flag");
        add("flag.ascended",      "bool", PropBindingKind::FLAG, 4, 0, 0, "含升华词缀 (Ascended)",    "Is Ascended",       "flag", "flag");
        add("flag.pet_bonus",     "bool", PropBindingKind::FLAG, 5, 0, 0, "含宠物加成",               "Has Pet Bonus",     "flag", "flag");
        add("flag.my_mastery",    "bool", PropBindingKind::FLAG, 6, 0, 0, "匹配当前职业专精",          "Matches Own Mastery","flag","flag");
        add("flag.other_mastery", "bool", PropBindingKind::FLAG, 7, 0, 0, "含其他职业专精",           "Has Other Mastery", "flag", "flag");
        add("flag.2h_melee",      "bool", PropBindingKind::FLAG, 8, 0, 0, "是双手近战武器",           "Is 2H Melee",       "flag", "flag");
        add("flag.retaliation",   "bool", PropBindingKind::FLAG, 9, 0, 0, "含反伤属性",               "Has Retaliation",   "flag", "flag");

        // 3. 角色基础属性（100% 对齐 Game.dll v1.3.1.2 实证表）
        add("oa",                 "number", PropBindingKind::CHAR_STAT, 21, 0, 0, "进攻能力 OA (固定值)",   "Offensive Ability",          "player");
        add("oa_pct",             "number", PropBindingKind::CHAR_STAT, 22, 0, 0, "进攻能力 OA (%)",        "Offensive Ability %",        "player");
        add("da",                 "number", PropBindingKind::CHAR_STAT, 23, 0, 0, "防御能力 DA (固定值)",   "Defensive Ability",          "player");
        add("da_pct",             "number", PropBindingKind::CHAR_STAT, 24, 0, 0, "防御能力 DA (%)",        "Defensive Ability %",        "player");
        add("hp",                 "number", PropBindingKind::CHAR_STAT,  4, 0, 0, "生命值 (固定)",          "Life",                       "player");
        add("hp_pct",             "number", PropBindingKind::CHAR_STAT,  4, 1, 0, "生命值 (%)",             "Life %",                     "player");
        add("energy",             "number", PropBindingKind::CHAR_STAT,  5, 0, 0, "能量值 (固定)",          "Energy",                     "player");
        add("energy_pct",         "number", PropBindingKind::CHAR_STAT,  5, 1, 0, "能量值 (%)",             "Energy %",                   "player");
        add("atk_spd",            "number", PropBindingKind::CHAR_STAT, 15, 1, 0, "攻击速度 (%)",           "Attack Speed %",             "player");
        add("cast_spd",           "number", PropBindingKind::CHAR_STAT, 16, 1, 0, "施法速度 (%)",           "Cast Speed %",               "player");
        add("move_spd",           "number", PropBindingKind::CHAR_STAT, 14, 1, 0, "移动速度 (%)",           "Run Speed %",                "player");
        add("tot_spd",            "number", PropBindingKind::CHAR_STAT, 13, 1, 0, "总速度 (%)",             "Total Speed %",              "player");
        add("wpn_base_spd",       "number", PropBindingKind::CHAR_STAT, 17, 0, 0, "武器基础攻速",           "Base Attack Speed",          "player");
        add("physique",           "number", PropBindingKind::CHAR_STAT,  1, 0, 0, "体格 (Physique)",        "Physique",                   "player");
        add("physique_pct",       "number", PropBindingKind::CHAR_STAT,  1, 1, 0, "体格 (%)",               "Physique %",                 "player");
        add("cunning",            "number", PropBindingKind::CHAR_STAT,  2, 0, 0, "灵巧 (Cunning)",         "Cunning",                    "player");
        add("cunning_pct",        "number", PropBindingKind::CHAR_STAT,  2, 1, 0, "灵巧 (%)",               "Cunning %",                  "player");
        add("spirit",             "number", PropBindingKind::CHAR_STAT,  3, 0, 0, "精神 (Spirit)",          "Spirit",                     "player");
        add("spirit_pct",         "number", PropBindingKind::CHAR_STAT,  3, 1, 0, "精神 (%)",               "Spirit %",                   "player");
        add("life_regen",         "number", PropBindingKind::CHAR_STAT,  6, 0, 0, "每秒生命回复",           "Life Regen",                 "player");
        add("life_regen_pct",     "number", PropBindingKind::CHAR_STAT,  6, 1, 0, "生命回复 (%)",           "Life Regen %",               "player");
        add("energy_regen",       "number", PropBindingKind::CHAR_STAT,  7, 0, 0, "每秒能量回复",           "Energy Regen",               "player");
        add("energy_regen_pct",   "number", PropBindingKind::CHAR_STAT,  7, 1, 0, "能量回复 (%)",           "Energy Regen %",             "player");
        add("constitution",       "number", PropBindingKind::CHAR_STAT, 10, 0, 0, "体质 (Constitution)",    "Constitution",               "player");
        add("constitution_pct",   "number", PropBindingKind::CHAR_STAT, 10, 1, 0, "体质 (%)",               "Constitution %",             "player");
        add("heal_inc",           "number", PropBindingKind::CHAR_STAT, 11, 1, 0, "治疗效果提升 (%)",       "Heal Increase %",            "player");
        add("run_spd_max",        "number", PropBindingKind::CHAR_STAT, 18, 1, 0, "移动速度上限 (%)",       "Max Run Speed %",            "player");
        add("atk_spd_max",        "number", PropBindingKind::CHAR_STAT, 19, 1, 0, "攻击速度上限 (%)",       "Max Attack Speed %",         "player");
        add("cast_spd_max",       "number", PropBindingKind::CHAR_STAT, 20, 1, 0, "施法速度上限 (%)",       "Max Cast Speed %",           "player");
        add("block_recovery_red", "number", PropBindingKind::CHAR_STAT, 25, 0, 0, "格挡恢复缩减 (%)",       "Block Recovery Reduction %", "player");
        add("energy_absorb",      "number", PropBindingKind::CHAR_STAT, 26, 0, 0, "法术吸能 (%)",           "Energy Absorption %",        "player");
        add("dodge",              "number", PropBindingKind::CHAR_STAT, 27, 0, 0, "躲避近战几率 (%)",       "Dodge Melee %",              "player");
        add("deflect",            "number", PropBindingKind::CHAR_STAT, 28, 0, 0, "偏转投射物几率 (%)",     "Deflect Projectiles %",      "player");
        add("req_red_weapon_str", "number", PropBindingKind::CHAR_STAT, 29, 0, 0, "武器体格需求降低 (%)",   "Weapon Physique Req Red %",  "player");
        add("req_red_melee_str",  "number", PropBindingKind::CHAR_STAT, 32, 0, 0, "近战体格需求降低 (%)",   "Melee Physique Req Red %",   "player");
        add("req_red_melee_dex",  "number", PropBindingKind::CHAR_STAT, 33, 0, 0, "近战灵巧需求降低 (%)",   "Melee Cunning Req Red %",    "player");
        add("req_red_melee_int",  "number", PropBindingKind::CHAR_STAT, 34, 0, 0, "近战精神需求降低 (%)",   "Melee Spirit Req Red %",     "player");
        add("req_red_hunting_dex","number", PropBindingKind::CHAR_STAT, 36, 0, 0, "远程灵巧需求降低 (%)",   "Ranged Cunning Req Red %",   "player");
        add("req_red_armor_str",  "number", PropBindingKind::CHAR_STAT, 47, 0, 0, "护甲体格需求降低 (%)",   "Armor Physique Req Red %",   "player");
        add("req_red_all",        "number", PropBindingKind::CHAR_STAT, 53, 0, 0, "全部属性需求降低 (%)",   "Global Req Reduction %",     "player");
        add("req_red_lvl",        "number", PropBindingKind::CHAR_STAT, 54, 0, 0, "等级需求降低",           "Level Req Reduction",        "player");
        add("exp_gain",           "number", PropBindingKind::CHAR_STAT, 55, 0, 0, "经验获取提升 (%)",       "Increased Experience %",     "player");
        add("gold_gain",          "number", PropBindingKind::CHAR_STAT, 56, 0, 0, "铁币获取提升 (%)",       "Increased Gold %",           "player");
        add("light_radius",       "number", PropBindingKind::CHAR_STAT, 57, 0, 0, "光照半径 (%)",           "Light Radius %",             "player");

        // 护甲 & 格挡加成（Game.dll 实证：CombatAttributeDefense_AbsorptionProtection::GetType() == 38，含基础护甲与词缀固定护甲）
        add("armor",              "number", PropBindingKind::COMBAT_STAT, 3, 38, 1, "装备护甲值 (含词缀护甲)", "Armor (Base + Bonus)",     "player");
        add("armor_pct",          "number", PropBindingKind::COMBAT_STAT, 4, 40, 1, "护甲值加成 (%)",           "Armor Bonus %",            "player");
        add("armor_absorb",       "number", PropBindingKind::COMBAT_STAT, 4, 39, 1, "护甲吸收加成 (%)",   "Armor Absorption %",         "player");
        add("reflect_red",        "number", PropBindingKind::COMBAT_STAT, 3, 63, 1, "反射伤害减免 (%)",   "Reflected Damage Red %",     "player");
        add("block_chance_mod",   "number", PropBindingKind::COMBAT_STAT, 3, 55, 1, "格挡几率加成 (%)",   "Block Chance Mod %",         "shield");
        add("block_dmg_mod",      "number", PropBindingKind::COMBAT_STAT, 3, 56, 1, "格挡伤害加成 (%)",   "Block Amount Mod %",         "shield");

        // SkillAttributeType (1..4)
        add("cdr",              "number", PropBindingKind::SKILL_STAT, 1, 0, 0, "技能冷却缩减 CDR (%)",   "Cooldown Reduction %",       "player");
        add("skill_energy_red", "number", PropBindingKind::SKILL_STAT, 2, 0, 0, "技能能量消耗缩减 (%)",   "Skill Energy Cost Red %",    "player");
        add("proj_spd",         "number", PropBindingKind::SKILL_STAT, 3, 0, 0, "投射物速度 (%)",         "Projectile Speed %",         "player");
        add("combo_cost_red",   "number", PropBindingKind::SKILL_STAT, 4, 0, 0, "连击充能消耗缩减 (%)",   "Combo Charge Spend Red %",   "player");

        // ShieldStat (0..3)
        add("block_chance",   "number", PropBindingKind::SHIELD_STAT, 0, 0, 0, "盾牌格挡几率 (%)",        "Block Chance %",             "shield");
        add("block_dmg",      "number", PropBindingKind::SHIELD_STAT, 1, 0, 0, "盾牌格挡伤害值",          "Damage Blocked",             "shield");
        add("block_absorb",   "number", PropBindingKind::SHIELD_STAT, 2, 0, 0, "盾牌格挡吸收",            "Block Absorption",           "shield");
        add("block_recovery", "number", PropBindingKind::SHIELD_STAT, 3, 0, 0, "盾牌格挡恢复时间 (ms)",   "Block Recovery (ms)",        "shield");

        // 4. 角色抗性 (domain=8 等效抗性 / domain=10 等效抗性上限，100% Game.dll v1.3.1.2 实证 ID)
        add("res.phys",       "number", PropBindingKind::COMBAT_STAT, 8,  2, 1, "物理抗性",       "Physical Res",     "resist");
        add("res.pierce",     "number", PropBindingKind::COMBAT_STAT, 8,  4, 1, "穿刺抗性",       "Pierce Res",       "resist");
        add("res.cold",       "number", PropBindingKind::COMBAT_STAT, 8,  5, 1, "冰冷抗性",       "Cold Res",         "resist");
        add("res.fire",       "number", PropBindingKind::COMBAT_STAT, 8,  6, 1, "火焰抗性",       "Fire Res",         "resist");
        add("res.poison",     "number", PropBindingKind::COMBAT_STAT, 8,  7, 1, "毒酸抗性",       "Poison/Acid Res",  "resist");
        add("res.lightning",  "number", PropBindingKind::COMBAT_STAT, 8,  8, 1, "闪电抗性",       "Lightning Res",    "resist");
        add("res.vit",        "number", PropBindingKind::COMBAT_STAT, 8,  9, 1, "活力抗性",       "Vitality Res",     "resist");
        add("res.chaos",      "number", PropBindingKind::COMBAT_STAT, 8, 10, 1, "混乱抗性",       "Chaos Res",        "resist");
        add("res.aether",     "number", PropBindingKind::COMBAT_STAT, 8, 11, 1, "虚化抗性",       "Aether Res",       "resist");
        add("res.disrupt",    "number", PropBindingKind::COMBAT_STAT, 8, 13, 1, "技能打断抗性",   "Disruption Res",   "resist");
        add("res.bleed",      "number", PropBindingKind::COMBAT_STAT, 8, 15, 1, "流血抗性",       "Bleeding Res",     "resist");
        add("res.slow",       "number", PropBindingKind::COMBAT_STAT, 8, 16, 1, "减速抗性",       "Slow Res",         "resist");
        add("res.life_leech", "number", PropBindingKind::COMBAT_STAT, 8, 20, 1, "生命偷取抗性",   "Life Leech Res",   "resist");
        add("res.mana_leech", "number", PropBindingKind::COMBAT_STAT, 8, 21, 1, "能量汲取抗性",   "Energy Leech Res", "resist");
        add("res.life_red",   "number", PropBindingKind::COMBAT_STAT, 8, 14, 1, "生命削减抗性",   "Life Red Res",     "resist");
        add("res.convert",    "number", PropBindingKind::COMBAT_STAT, 8, 51, 1, "策反/控制免疫抗性","Convert Res",    "resist");
        add("res.stun",       "number", PropBindingKind::COMBAT_STAT, 8, 42, 1, "晕眩抗性",       "Stun Res",         "resist");
        add("res.sleep",      "number", PropBindingKind::COMBAT_STAT, 8, 43, 1, "睡眠抗性",       "Sleep Res",        "resist");
        add("res.trap",       "number", PropBindingKind::COMBAT_STAT, 8, 44, 1, "禁锢抗性",       "Trap Res",         "resist");
        add("res.freeze",     "number", PropBindingKind::COMBAT_STAT, 8, 45, 1, "冰冻抗性",       "Freeze Res",       "resist");
        add("res.petrify",    "number", PropBindingKind::COMBAT_STAT, 8, 46, 1, "石化抗性",       "Petrify Res",      "resist");
        add("res.cc",         "number", PropBindingKind::COMBAT_STAT, 8, 54, 1, "全控制抗性",     "Crowd Control Res","resist");
        add("res.elem",       "number", PropBindingKind::COMBAT_STAT, 3, 58, 1, "元素抗性",       "Elemental Res",    "resist");
        add("res.all",        "number", PropBindingKind::COMBAT_STAT, 3, 60, 1, "所有抗性",       "All Res",          "resist");

        // 缩短所受持续伤时长% (CombatDomain::DEFENSE_DUR = 12)
        add("res_dur.poison",    "number", PropBindingKind::COMBAT_STAT, 12,  7, 2, "缩短中毒时长 (%)", "Reduced Poison Dur %",    "resist");
        add("res_dur.bleed",     "number", PropBindingKind::COMBAT_STAT, 12, 15, 2, "缩短流血时长 (%)", "Reduced Bleeding Dur %",  "resist");
        add("res_dur.fire",      "number", PropBindingKind::COMBAT_STAT, 12,  6, 2, "缩短燃烧时长 (%)", "Reduced Burn Dur %",      "resist");
        add("res_dur.cold",      "number", PropBindingKind::COMBAT_STAT, 12,  5, 2, "缩短霜燃时长 (%)", "Reduced Frostburn Dur %", "resist");
        add("res_dur.lightning", "number", PropBindingKind::COMBAT_STAT, 12,  8, 2, "缩短触电时长 (%)", "Reduced Electrocute Dur %","resist");

        add("res_max.phys",      "number", PropBindingKind::COMBAT_STAT, 10,  2, 1, "物理抗性上限", "Max Physical Res",  "resist");
        add("res_max.pierce",    "number", PropBindingKind::COMBAT_STAT, 10,  4, 1, "穿刺抗性上限", "Max Pierce Res",    "resist");
        add("res_max.cold",      "number", PropBindingKind::COMBAT_STAT, 10,  5, 1, "冰冷抗性上限", "Max Cold Res",      "resist");
        add("res_max.fire",      "number", PropBindingKind::COMBAT_STAT, 10,  6, 1, "火焰抗性上限", "Max Fire Res",      "resist");
        add("res_max.poison",    "number", PropBindingKind::COMBAT_STAT, 10,  7, 1, "毒酸抗性上限", "Max Poison Res",    "resist");
        add("res_max.lightning", "number", PropBindingKind::COMBAT_STAT, 10,  8, 1, "闪电抗性上限", "Max Lightning Res", "resist");
        add("res_max.vit",       "number", PropBindingKind::COMBAT_STAT, 10,  9, 1, "活力抗性上限", "Max Vitality Res",  "resist");
        add("res_max.chaos",     "number", PropBindingKind::COMBAT_STAT, 10, 10, 1, "混乱抗性上限", "Max Chaos Res",     "resist");
        add("res_max.aether",    "number", PropBindingKind::COMBAT_STAT, 10, 11, 1, "虚化抗性上限", "Max Aether Res",    "resist");
        add("res_max.bleed",     "number", PropBindingKind::COMBAT_STAT, 10, 15, 1, "流血抗性上限", "Max Bleeding Res",  "resist");
        add("res_max.all",       "number", PropBindingKind::COMBAT_STAT,  7, 64, 1, "所有抗性上限", "All Max Res",       "resist");

        // 5. 角色伤害/进攻加成（100% Game.dll v1.3.1.2 实证 ID）
        add("dmg.all",            "number", PropBindingKind::COMBAT_STAT, 2, 60, 1, "所有伤害 (%)",         "All Damage %",         "damage");
        add("dmg.elem",           "number", PropBindingKind::COMBAT_STAT, 2, 58, 1, "元素伤害 (%)",         "Elemental Damage %",   "damage");
        add("dmg.phys",           "number", PropBindingKind::COMBAT_STAT, 9,  2, 1, "物理伤害 (%)",         "Physical Damage %",    "damage");
        add("dmg.pierce",         "number", PropBindingKind::COMBAT_STAT, 9,  4, 1, "穿刺伤害 (%)",         "Pierce Damage %",      "damage");
        add("dmg.cold",           "number", PropBindingKind::COMBAT_STAT, 9,  5, 1, "冰冷伤害 (%)",         "Cold Damage %",        "damage");
        add("dmg.fire",           "number", PropBindingKind::COMBAT_STAT, 9,  6, 1, "火焰伤害 (%)",         "Fire Damage %",        "damage");
        add("dmg.poison",         "number", PropBindingKind::COMBAT_STAT, 9,  7, 1, "酸毒伤害 (%)",         "Acid/Poison Damage %", "damage");
        add("dmg.lightning",      "number", PropBindingKind::COMBAT_STAT, 9,  8, 1, "闪电伤害 (%)",         "Lightning Damage %",   "damage");
        add("dmg.vit",            "number", PropBindingKind::COMBAT_STAT, 9,  9, 1, "活力伤害 (%)",         "Vitality Damage %",    "damage");
        add("dmg.chaos",          "number", PropBindingKind::COMBAT_STAT, 9, 10, 1, "混乱伤害 (%)",         "Chaos Damage %",       "damage");
        add("dmg.aether",         "number", PropBindingKind::COMBAT_STAT, 9, 11, 1, "虚化伤害 (%)",         "Aether Damage %",      "damage");
        add("dmg.trauma",         "number", PropBindingKind::COMBAT_STAT, 9,  2, 2, "内伤伤害 (%)",         "Internal Trauma %",    "damage");
        add("dmg.frostburn",      "number", PropBindingKind::COMBAT_STAT, 9,  5, 2, "霜燃伤害 (%)",         "Frostburn Damage %",   "damage");
        add("dmg.burn",           "number", PropBindingKind::COMBAT_STAT, 9,  6, 2, "燃烧伤害 (%)",         "Burn Damage %",        "damage");
        add("dmg.poison_dot",     "number", PropBindingKind::COMBAT_STAT, 9,  7, 2, "毒素伤害 (%)",         "Poison DoT Damage %",  "damage");
        add("dmg.electrocute",    "number", PropBindingKind::COMBAT_STAT, 9,  8, 2, "触电伤害 (%)",         "Electrocute Damage %", "damage");
        add("dmg.decay",          "number", PropBindingKind::COMBAT_STAT, 9,  9, 2, "活力衰减伤害 (%)",     "Vitality Decay %",     "damage");
        add("dmg.bleed",          "number", PropBindingKind::COMBAT_STAT, 9, 15, 2, "流血伤害 (%)",         "Bleeding Damage %",    "damage");
        // DoT 持续时间加成% (CombatDomain::OFFENSE_DUR_MOD = 11)
        add("dmg_dur.trauma",     "number", PropBindingKind::COMBAT_STAT, 11,  2, 2, "内伤持续时间 (%)",     "Trauma Duration %",     "damage");
        add("dmg_dur.frostburn",  "number", PropBindingKind::COMBAT_STAT, 11,  5, 2, "霜燃持续时间 (%)",     "Frostburn Duration %",  "damage");
        add("dmg_dur.burn",       "number", PropBindingKind::COMBAT_STAT, 11,  6, 2, "燃烧持续时间 (%)",     "Burn Duration %",       "damage");
        add("dmg_dur.poison",     "number", PropBindingKind::COMBAT_STAT, 11,  7, 2, "毒素持续时间 (%)",     "Poison Duration %",     "damage");
        add("dmg_dur.electrocute","number", PropBindingKind::COMBAT_STAT, 11,  8, 2, "触电持续时间 (%)",     "Electrocute Duration %","damage");
        add("dmg_dur.decay",      "number", PropBindingKind::COMBAT_STAT, 11,  9, 2, "活力衰减持续时间 (%)", "Decay Duration %",      "damage");
        add("dmg_dur.bleed",      "number", PropBindingKind::COMBAT_STAT, 11, 15, 2, "流血持续时间 (%)",     "Bleeding Duration %",   "damage");
        // 攻击点伤最小值 (OFFENSE_MIN = 0)
        add("flat_dmg.phys",      "number", PropBindingKind::COMBAT_STAT, 0,  2, 1, "物理点伤 (最小)",      "Flat Physical Dmg",    "damage");
        add("flat_dmg.pierce",    "number", PropBindingKind::COMBAT_STAT, 0,  4, 1, "穿刺点伤 (最小)",      "Flat Pierce Dmg",      "damage");
        add("flat_dmg.cold",      "number", PropBindingKind::COMBAT_STAT, 0,  5, 1, "冰冷点伤 (最小)",      "Flat Cold Dmg",        "damage");
        add("flat_dmg.fire",      "number", PropBindingKind::COMBAT_STAT, 0,  6, 1, "火焰点伤 (最小)",      "Flat Fire Dmg",        "damage");
        add("flat_dmg.poison",    "number", PropBindingKind::COMBAT_STAT, 0,  7, 1, "酸性点伤 (最小)",      "Flat Acid Dmg",        "damage");
        add("flat_dmg.lightning", "number", PropBindingKind::COMBAT_STAT, 0,  8, 1, "闪电点伤 (最小)",      "Flat Lightning Dmg",   "damage");
        add("flat_dmg.vit",       "number", PropBindingKind::COMBAT_STAT, 0,  9, 1, "活力点伤 (最小)",      "Flat Vitality Dmg",    "damage");
        add("flat_dmg.chaos",     "number", PropBindingKind::COMBAT_STAT, 0, 10, 1, "混乱点伤 (最小)",      "Flat Chaos Dmg",       "damage");
        add("flat_dmg.aether",    "number", PropBindingKind::COMBAT_STAT, 0, 11, 1, "虚化点伤 (最小)",      "Flat Aether Dmg",      "damage");
        add("flat_dmg.elem",      "number", PropBindingKind::COMBAT_STAT, 0, 58, 1, "元素点伤 (最小)",      "Flat Elemental Dmg",   "damage");
        add("flat_dmg.trauma",    "number", PropBindingKind::COMBAT_STAT, 0,  2, 2, "内伤点伤 (最小)",      "Flat Trauma Dmg",      "damage");
        add("flat_dmg.frostburn", "number", PropBindingKind::COMBAT_STAT, 0,  5, 2, "霜燃点伤 (最小)",      "Flat Frostburn Dmg",   "damage");
        add("flat_dmg.burn",      "number", PropBindingKind::COMBAT_STAT, 0,  6, 2, "燃烧点伤 (最小)",      "Flat Burn Dmg",        "damage");
        add("flat_dmg.poison_dot","number", PropBindingKind::COMBAT_STAT, 0,  7, 2, "毒素点伤 (最小)",      "Flat Poison DoT Dmg",  "damage");
        add("flat_dmg.electrocute","number",PropBindingKind::COMBAT_STAT, 0,  8, 2, "触电点伤 (最小)",      "Flat Electrocute Dmg", "damage");
        add("flat_dmg.decay",     "number", PropBindingKind::COMBAT_STAT, 0,  9, 2, "活力衰减点伤 (最小)",  "Flat Decay Dmg",       "damage");
        add("flat_dmg.bleed",     "number", PropBindingKind::COMBAT_STAT, 0, 15, 2, "流血点伤 (最小)",      "Flat Bleeding Dmg",    "damage");
        // 反伤点伤与反伤加成 (RETAL_MIN = 5 / RETAL_MOD = 6)
        add("retal.phys",         "number", PropBindingKind::COMBAT_STAT, 5,  2, 1, "物理反伤 (最小)",      "Physical Retaliation", "damage");
        add("retal.pierce",       "number", PropBindingKind::COMBAT_STAT, 5,  4, 1, "穿刺反伤 (最小)",      "Pierce Retaliation",   "damage");
        add("retal.cold",         "number", PropBindingKind::COMBAT_STAT, 5,  5, 1, "冰冷反伤 (最小)",      "Cold Retaliation",     "damage");
        add("retal.fire",         "number", PropBindingKind::COMBAT_STAT, 5,  6, 1, "火焰反伤 (最小)",      "Fire Retaliation",     "damage");
        add("retal.poison",       "number", PropBindingKind::COMBAT_STAT, 5,  7, 1, "酸毒反伤 (最小)",      "Acid Retaliation",     "damage");
        add("retal.lightning",    "number", PropBindingKind::COMBAT_STAT, 5,  8, 1, "闪电反伤 (最小)",      "Lightning Retaliation","damage");
        add("retal.vit",          "number", PropBindingKind::COMBAT_STAT, 5,  9, 1, "活力反伤 (最小)",      "Vitality Retaliation", "damage");
        add("retal.chaos",        "number", PropBindingKind::COMBAT_STAT, 5, 10, 1, "混乱反伤 (最小)",      "Chaos Retaliation",    "damage");
        add("retal.aether",       "number", PropBindingKind::COMBAT_STAT, 5, 11, 1, "虚化反伤 (最小)",      "Aether Retaliation",   "damage");
        add("retal.elem",         "number", PropBindingKind::COMBAT_STAT, 5, 58, 1, "元素反伤 (最小)",      "Elemental Retaliation","damage");
        add("retal.slow_atk",     "number", PropBindingKind::COMBAT_STAT, 5, 17, 2, "反伤降低目标攻速 (%)", "Retal Slow Atk Spd %", "damage");
        add("retal_mod.phys",     "number", PropBindingKind::COMBAT_STAT, 6,  2, 1, "物理反伤加成 (%)",     "Physical Retal %",     "damage");
        add("retal_mod.fire",     "number", PropBindingKind::COMBAT_STAT, 6,  6, 1, "火焰反伤加成 (%)",     "Fire Retal %",         "damage");
        add("retal_mod.poison",   "number", PropBindingKind::COMBAT_STAT, 6,  7, 1, "酸毒反伤加成 (%)",     "Acid Retal %",         "damage");
        add("retal_mod.lightning","number", PropBindingKind::COMBAT_STAT, 6,  8, 1, "闪电反伤加成 (%)",     "Lightning Retal %",    "damage");
        // 进攻特效/减益/控制（全量补齐随机词缀与浮动底材属性）
        add("dmg.crit",           "number", PropBindingKind::COMBAT_STAT, 2, 59, 1, "暴击伤害 (%)",         "Crit Damage %",        "damage");
        add("dmg.lifesteal",      "number", PropBindingKind::COMBAT_STAT, 0, 20, 1, "生命偷取 ADCTH (%)",   "Life Leech %",         "damage");
        add("dmg.armor_pierce",   "number", PropBindingKind::COMBAT_STAT, 0,  3, 1, "武器穿甲比 (%)",       "Armor Piercing %",     "damage");
        add("dmg.retal_all",      "number", PropBindingKind::COMBAT_STAT, 6, 60, 1, "所有反伤 (%)",         "All Retaliation %",    "damage");
        add("dmg.target_dmg_red", "number", PropBindingKind::COMBAT_STAT, 0, 28, 2, "降低目标伤害 (%)",     "Target Damage Red %",  "damage");
        add("dmg.rr_pct",         "number", PropBindingKind::COMBAT_STAT, 0, 32, 2, "百分比降低目标抗性",   "Reduced Target Res %", "damage");
        add("dmg.rr_flat",        "number", PropBindingKind::COMBAT_STAT, 0, 33, 2, "固定降低目标抗性 (RR)","Flat Reduced Res",     "damage");
        add("dmg.phys_red",       "number", PropBindingKind::COMBAT_STAT, 0, 30, 2, "降低目标物理伤害 (%)", "Reduced Target Phys %","damage");
        add("dmg.phys_rr_pct",    "number", PropBindingKind::COMBAT_STAT, 0, 34, 2, "百分比降目标物理抗性", "Reduced Target Phys Res%","damage");
        add("dmg.armor_shred",    "number", PropBindingKind::COMBAT_STAT, 0, 25, 2, "降低目标护甲值",       "Reduced Target Armor", "damage");
        add("dmg.da_shred",       "number", PropBindingKind::COMBAT_STAT, 0, 23, 2, "降低目标防御能力 DA",  "Reduced Target DA",    "damage");
        add("dmg.oa_shred",       "number", PropBindingKind::COMBAT_STAT, 0, 22, 2, "降低目标进攻能力 OA",  "Reduced Target OA",    "damage");
        add("dmg.life_red",       "number", PropBindingKind::COMBAT_STAT, 0, 14, 1, "削减目标当前生命 (%)", "% Reduction Enemy HP", "damage");
        add("dmg.mana_leach",     "number", PropBindingKind::COMBAT_STAT, 0, 21, 2, "能量汲取",             "Energy Leech",         "damage");
        add("dmg.mana_burn",      "number", PropBindingKind::COMBAT_STAT, 0, 12, 1, "能量燃烧",             "Energy Burn",          "damage");
        add("dmg.stun_dur_mod",   "number", PropBindingKind::COMBAT_STAT, 2, 42, 1, "晕眩持续时间加成 (%)", "Stun Duration Mod %",  "damage");
        add("dmg.stun_dur",       "number", PropBindingKind::COMBAT_STAT, 0, 42, 1, "晕眩目标时长 (秒)",    "Stun Target (s)",      "damage");
        add("dmg.freeze_dur",     "number", PropBindingKind::COMBAT_STAT, 0, 45, 1, "冰冻目标时长 (秒)",    "Freeze Target (s)",    "damage");
        add("dmg.confusion_dur",  "number", PropBindingKind::COMBAT_STAT, 0, 53, 1, "混乱目标时长 (秒)",    "Confuse Target (s)",   "damage");
        add("dmg.slow_tot",       "number", PropBindingKind::COMBAT_STAT, 0, 16, 2, "减速目标总速 (%)",     "Slow Target Speed %",  "damage");
        add("dmg.slow_run",       "number", PropBindingKind::COMBAT_STAT, 0, 19, 2, "减速目标移速 (%)",     "Slow Target Move %",   "damage");
        add("dmg.slow_atk",       "number", PropBindingKind::COMBAT_STAT, 0, 17, 2, "减速目标攻速 (%)",     "Slow Target Atk %",    "damage");
        add("dmg.fumble",         "number", PropBindingKind::COMBAT_STAT, 0, 26, 2, "目标攻击失误几率 (%)", "Target Fumble %",      "damage");

        // 5.5 种族歧视伤害加成%（Game.dll 实证：150 条随机词缀可生成；种族减伤为纯固定值故不纳入）
        add("racial_dmg.any",               "number", PropBindingKind::RACIAL_DMG,  0, 0, 0, "对任意种族伤害加成 (%)",         "Max Racial Damage %",            "racial");
        add("racial_dmg.undead",            "number", PropBindingKind::RACIAL_DMG,  1, 0, 0, "对亡灵伤害加成 (%)",             "Damage to Undead %",             "racial");
        add("racial_dmg.beastkin",          "number", PropBindingKind::RACIAL_DMG,  2, 0, 0, "对兽人伤害加成 (%)",             "Damage to Beastkin %",           "racial");
        add("racial_dmg.aetherial",         "number", PropBindingKind::RACIAL_DMG,  3, 0, 0, "对虚灵伤害加成 (%)",             "Damage to Aetherials %",         "racial");
        add("racial_dmg.chthonic",          "number", PropBindingKind::RACIAL_DMG,  4, 0, 0, "对冥煞伤害加成 (%)",             "Damage to Chthonics %",          "racial");
        add("racial_dmg.aether_corruption", "number", PropBindingKind::RACIAL_DMG,  5, 0, 0, "对虚灵腐朽仆从伤害加成 (%)",     "Damage to Aether Corruption %",  "racial");
        add("racial_dmg.eldritch",          "number", PropBindingKind::RACIAL_DMG,  7, 0, 0, "对邪术生物伤害加成 (%)",         "Damage to Eldritch %",           "racial");
        add("racial_dmg.insectoid",         "number", PropBindingKind::RACIAL_DMG,  8, 0, 0, "对昆虫族伤害加成 (%)",           "Damage to Insectoids %",         "racial");
        add("racial_dmg.human",             "number", PropBindingKind::RACIAL_DMG,  9, 0, 0, "对人类伤害加成 (%)",             "Damage to Humans %",             "racial");
        add("racial_dmg.beast",             "number", PropBindingKind::RACIAL_DMG, 12, 0, 0, "对野兽伤害加成 (%)",             "Damage to Beasts %",             "racial");

        // 6. 宠物加成属性（100% Game.dll v1.3.1.2 实证 ID）
        add("pet.dmg_all",       "number", PropBindingKind::PET_COMBAT, 2, 60, 1, "宠物所有伤害 (%)",    "Pet All Damage %",     "pet");
        add("pet.crit",          "number", PropBindingKind::PET_COMBAT, 2, 59, 1, "宠物暴击伤害 (%)",    "Pet Crit Damage %",    "pet");
        add("pet.retal_all",     "number", PropBindingKind::PET_COMBAT, 6, 60, 1, "宠物所有反伤 (%)",    "Pet All Retaliation %","pet");
        add("pet.armor_pct",     "number", PropBindingKind::PET_COMBAT, 4, 40, 1, "宠物护甲加成 (%)",    "Pet Armor Bonus %",    "pet");
        add("pet.dmg.phys",      "number", PropBindingKind::PET_COMBAT, 9,  2, 1, "宠物物理伤害 (%)",    "Pet Physical Dmg %",   "pet");
        add("pet.dmg.cold",      "number", PropBindingKind::PET_COMBAT, 9,  5, 1, "宠物冰冷伤害 (%)",    "Pet Cold Dmg %",       "pet");
        add("pet.dmg.fire",      "number", PropBindingKind::PET_COMBAT, 9,  6, 1, "宠物火焰伤害 (%)",    "Pet Fire Dmg %",       "pet");
        add("pet.dmg.poison",    "number", PropBindingKind::PET_COMBAT, 9,  7, 1, "宠物毒酸伤害 (%)",    "Pet Acid Dmg %",       "pet");
        add("pet.dmg.lightning", "number", PropBindingKind::PET_COMBAT, 9,  8, 1, "宠物闪电伤害 (%)",    "Pet Lightning Dmg %",  "pet");
        add("pet.dmg.vit",       "number", PropBindingKind::PET_COMBAT, 9,  9, 1, "宠物活力伤害 (%)",    "Pet Vitality Dmg %",   "pet");
        add("pet.dmg.chaos",     "number", PropBindingKind::PET_COMBAT, 9, 10, 1, "宠物混乱伤害 (%)",    "Pet Chaos Dmg %",      "pet");
        add("pet.dmg.aether",    "number", PropBindingKind::PET_COMBAT, 9, 11, 1, "宠物虚化伤害 (%)",    "Pet Aether Dmg %",     "pet");
        add("pet.dmg.bleed",     "number", PropBindingKind::PET_COMBAT, 9, 15, 2, "宠物流血伤害 (%)",    "Pet Bleeding Dmg %",   "pet");
        add("pet.dmg.trauma",    "number", PropBindingKind::PET_COMBAT, 9,  2, 2, "宠物内伤伤害 (%)",    "Pet Trauma Dmg %",     "pet");
        add("pet.dmg.frostburn", "number", PropBindingKind::PET_COMBAT, 9,  5, 2, "宠物霜燃伤害 (%)",    "Pet Frostburn Dmg %",  "pet");
        add("pet.dmg.burn",      "number", PropBindingKind::PET_COMBAT, 9,  6, 2, "宠物燃烧伤害 (%)",    "Pet Burn Dmg %",       "pet");
        add("pet.dmg.poison_dot","number", PropBindingKind::PET_COMBAT, 9,  7, 2, "宠物毒素伤害 (%)",    "Pet Poison DoT Dmg %", "pet");
        add("pet.dmg.electrocute","number",PropBindingKind::PET_COMBAT, 9,  8, 2, "宠物触电伤害 (%)",    "Pet Electrocute Dmg %","pet");
        add("pet.dmg.decay",     "number", PropBindingKind::PET_COMBAT, 9,  9, 2, "宠物活力衰减 (%)",    "Pet Decay Dmg %",      "pet");
        add("pet.dmg_dur.bleed", "number", PropBindingKind::PET_COMBAT, 11,15, 2, "宠物流血时长 (%)",    "Pet Bleeding Dur %",   "pet");
        add("pet.dmg_dur.poison","number", PropBindingKind::PET_COMBAT, 11, 7, 2, "宠物毒素时长 (%)",    "Pet Poison Dur %",     "pet");
        add("pet.flat_dmg.phys", "number", PropBindingKind::PET_COMBAT, 0,  2, 1, "宠物物理点伤",        "Pet Flat Physical",    "pet");
        add("pet.flat_dmg.cold", "number", PropBindingKind::PET_COMBAT, 0,  5, 1, "宠物冰冷点伤",        "Pet Flat Cold",        "pet");
        add("pet.flat_dmg.fire", "number", PropBindingKind::PET_COMBAT, 0,  6, 1, "宠物火焰点伤",        "Pet Flat Fire",        "pet");
        add("pet.flat_dmg.poison","number",PropBindingKind::PET_COMBAT, 0,  7, 1, "宠物毒酸点伤",        "Pet Flat Acid",        "pet");
        add("pet.flat_dmg.lightning","number",PropBindingKind::PET_COMBAT,0,8, 1, "宠物闪电点伤",        "Pet Flat Lightning",   "pet");
        add("pet.flat_dmg.vit",  "number", PropBindingKind::PET_COMBAT, 0,  9, 1, "宠物活力点伤",        "Pet Flat Vitality",    "pet");
        add("pet.flat_dmg.chaos","number", PropBindingKind::PET_COMBAT, 0, 10, 1, "宠物混乱点伤",        "Pet Flat Chaos",       "pet");
        add("pet.flat_dmg.aether","number",PropBindingKind::PET_COMBAT, 0, 11, 1, "宠物虚化点伤",        "Pet Flat Aether",      "pet");
        add("pet.flat_dmg.elem", "number", PropBindingKind::PET_COMBAT, 0, 58, 1, "宠物元素点伤",        "Pet Flat Elemental",   "pet");
        add("pet.flat_dmg.bleed","number", PropBindingKind::PET_COMBAT, 0, 15, 2, "宠物流血点伤",        "Pet Flat Bleeding",    "pet");
        add("pet.retal.poison",  "number", PropBindingKind::PET_COMBAT, 5,  7, 1, "宠物毒酸反伤",        "Pet Acid Retaliation", "pet");
        add("pet.dmg.elem",      "number", PropBindingKind::PET_COMBAT, 9, 58, 1, "宠物元素伤害 (%)",    "Pet Elemental Dmg %",  "pet");
        add("pet.hp",            "number", PropBindingKind::PET_CHAR,   4,  0, 0, "宠物生命值 (固定)",   "Pet Life",             "pet");
        add("pet.hp_pct",        "number", PropBindingKind::PET_CHAR,   4,  1, 0, "宠物生命值 (%)",      "Pet Life %",           "pet");
        add("pet.oa",            "number", PropBindingKind::PET_CHAR,  21,  0, 0, "宠物进攻能力 OA",     "Pet OA",               "pet");
        add("pet.oa_pct",        "number", PropBindingKind::PET_CHAR,  22,  0, 0, "宠物进攻能力 OA (%)", "Pet OA %",             "pet");
        add("pet.da",            "number", PropBindingKind::PET_CHAR,  23,  0, 0, "宠物防御能力 DA",     "Pet DA",               "pet");
        add("pet.da_pct",        "number", PropBindingKind::PET_CHAR,  24,  0, 0, "宠物防御能力 DA (%)", "Pet DA %",             "pet");
        add("pet.atk_spd",       "number", PropBindingKind::PET_CHAR,  15,  1, 0, "宠物攻击速度 (%)",    "Pet Attack Speed %",   "pet");
        add("pet.cast_spd",      "number", PropBindingKind::PET_CHAR,  16,  1, 0, "宠物施法速度 (%)",    "Pet Cast Speed %",     "pet");
        add("pet.move_spd",      "number", PropBindingKind::PET_CHAR,  14,  1, 0, "宠物移动速度 (%)",    "Pet Move Speed %",     "pet");
        add("pet.tot_spd",       "number", PropBindingKind::PET_CHAR,  13,  1, 0, "宠物总速度 (%)",      "Pet Total Speed %",    "pet");

        add("pet.res.phys",      "number", PropBindingKind::PET_COMBAT, 8,  2, 1, "宠物物理抗性",   "Pet Physical Res",  "pet");
        add("pet.res.pierce",    "number", PropBindingKind::PET_COMBAT, 8,  4, 1, "宠物穿刺抗性",   "Pet Pierce Res",    "pet");
        add("pet.res.cold",      "number", PropBindingKind::PET_COMBAT, 8,  5, 1, "宠物冰冷抗性",   "Pet Cold Res",      "pet");
        add("pet.res.fire",      "number", PropBindingKind::PET_COMBAT, 8,  6, 1, "宠物火焰抗性",   "Pet Fire Res",      "pet");
        add("pet.res.poison",    "number", PropBindingKind::PET_COMBAT, 8,  7, 1, "宠物毒酸抗性",   "Pet Poison Res",    "pet");
        add("pet.res.lightning", "number", PropBindingKind::PET_COMBAT, 8,  8, 1, "宠物闪电抗性",   "Pet Lightning Res", "pet");
        add("pet.res.vit",       "number", PropBindingKind::PET_COMBAT, 8,  9, 1, "宠物活力抗性",   "Pet Vitality Res",  "pet");
        add("pet.res.chaos",     "number", PropBindingKind::PET_COMBAT, 8, 10, 1, "宠物混乱抗性",   "Pet Chaos Res",     "pet");
        add("pet.res.aether",    "number", PropBindingKind::PET_COMBAT, 8, 11, 1, "宠物虚化抗性",   "Pet Aether Res",    "pet");
        add("pet.res.bleed",     "number", PropBindingKind::PET_COMBAT, 8, 15, 1, "宠物流血抗性",   "Pet Bleeding Res",  "pet");
        add("pet.res.slow",      "number", PropBindingKind::PET_COMBAT, 8, 16, 1, "宠物减速抗性",   "Pet Slow Res",      "pet");
        add("pet.res.stun",      "number", PropBindingKind::PET_COMBAT, 8, 42, 1, "宠物晕眩抗性",   "Pet Stun Res",      "pet");
        add("pet.res.trap",      "number", PropBindingKind::PET_COMBAT, 8, 44, 1, "宠物禁锢抗性",   "Pet Trap Res",      "pet");
        add("pet.res.freeze",    "number", PropBindingKind::PET_COMBAT, 8, 45, 1, "宠物冰冻抗性",   "Pet Freeze Res",    "pet");
        add("pet.res.petrify",   "number", PropBindingKind::PET_COMBAT, 8, 46, 1, "宠物石化抗性",   "Pet Petrify Res",   "pet");
        add("pet.res.cc",        "number", PropBindingKind::PET_COMBAT, 8, 54, 1, "宠物全控抗性",     "Pet CC Res",        "pet");
        add("pet.res.convert",   "number", PropBindingKind::PET_COMBAT, 8, 51, 1, "宠物策反免疫抗性", "Pet Convert Res",   "pet");
        add("pet.res.life_red",  "number", PropBindingKind::PET_COMBAT, 8, 14, 1, "宠物生命削减抗性", "Pet Life Red Res",  "pet");
        add("pet.res.elem",      "number", PropBindingKind::PET_COMBAT, 8, 58, 1, "宠物元素抗性",     "Pet Elemental Res", "pet");

        add("pet.res_max.cold",      "number", PropBindingKind::PET_COMBAT, 10,  5, 1, "宠物冰冷抗性上限", "Pet Max Cold Res",      "pet");
        add("pet.res_max.fire",      "number", PropBindingKind::PET_COMBAT, 10,  6, 1, "宠物火焰抗性上限", "Pet Max Fire Res",      "pet");
        add("pet.res_max.poison",    "number", PropBindingKind::PET_COMBAT, 10,  7, 1, "宠物毒酸抗性上限", "Pet Max Poison Res",    "pet");
        add("pet.res_max.lightning", "number", PropBindingKind::PET_COMBAT, 10,  8, 1, "宠物闪电抗性上限", "Pet Max Lightning Res", "pet");
        add("pet.res_max.vit",       "number", PropBindingKind::PET_COMBAT, 10,  9, 1, "宠物活力抗性上限", "Pet Max Vitality Res",  "pet");
        add("pet.res_max.chaos",     "number", PropBindingKind::PET_COMBAT, 10, 10, 1, "宠物混乱抗性上限", "Pet Max Chaos Res",     "pet");
        add("pet.res_max.aether",    "number", PropBindingKind::PET_COMBAT, 10, 11, 1, "宠物虚化抗性上限", "Pet Max Aether Res",    "pet");

        // 7. 全技能等级加成
        add("skills.all", "number", PropBindingKind::ALL_SKILLS, 0, 0, 0, "+全技能等级", "+All Skills", "skill");

        // 8. 伤害转化（100% Game.dll v1.3.1.2 实证 ID）
        struct DmgPair { const char* name; const char* zh; const char* en; uint32_t id; };
        constexpr DmgPair kDmg[] = {
            {"phys",      "物理", "Physical",  2},
            {"pierce",    "穿刺", "Pierce",    4},
            {"cold",      "冰冷", "Cold",      5},
            {"fire",      "火焰", "Fire",      6},
            {"poison",    "毒酸", "Acid",      7},
            {"lightning", "闪电", "Lightning", 8},
            {"vit",       "活力", "Vitality",  9},
            {"chaos",     "混乱", "Chaos",    10},
            {"aether",    "虚化", "Aether",   11},
            {"bleed",     "流血", "Bleeding", 15},
            {"elem",      "元素", "Elemental",58},
        };
        for (const auto& f : kDmg) {
            for (const auto& t : kDmg) {
                if (f.id == t.id) continue;
                add(std::string("conv.") + f.name + "_to_" + t.name,
                    "number", PropBindingKind::CONVERSION, 0, f.id, t.id,
                    std::string(f.zh) + "转" + t.zh + " (%)",
                    std::string(f.en) + " to " + t.en + " %",
                    "conversion");
                add(std::string("pet.conv.") + f.name + "_to_" + t.name,
                    "number", PropBindingKind::CONVERSION, 1, f.id, t.id,
                    std::string("宠物") + f.zh + "转" + t.zh + " (%)",
                    std::string("Pet ") + f.en + " to " + t.en + " %",
                    "conversion");
            }
        }
        return v;
    }();
    return props;
}

const std::string& getRuntimeSchemaJson() {
    static const std::string cached = []() {
        std::ostringstream oss;
        oss << "{\n";
        oss << "  \"schemaVersion\": " << kRuntimeSchemaVersion << ",\n";
        oss << "  \"abiVersion\": " << GDSF_EXT_ABI_VERSION << ",\n";
        oss << "  \"game\": {\n";
        oss << "    \"version\": \"" << kTargetGameVersion << "\",\n";
        oss << "    \"architecture\": \"" << kTargetGameArch << "\",\n";
        oss << "    \"steamBuildId\": " << kTargetSteamBuildId << ",\n";
        oss << "    \"recommendedProxy\": \"" << kRecommendedProxy << "\",\n";
        oss << "    \"recommendedProxyMarker\": \"" << kRecommendedProxyMarker << "\",\n";
        oss << "    \"modules\": [\n";
        for (size_t i = 0; i < kTargetGameModuleCount; ++i) {
            char tsBuf[16];
            std::snprintf(tsBuf, sizeof(tsBuf), "0x%08X", kTargetGameModules[i].peTimestamp);
            oss << "      {\"name\": \"" << kTargetGameModules[i].name
                << "\", \"size\": " << kTargetGameModules[i].fileSize
                << ", \"peTimestamp\": " << kTargetGameModules[i].peTimestamp
                << ", \"peTimestampHex\": \"" << tsBuf << "\"}"
                << (i + 1 < kTargetGameModuleCount ? "," : "") << "\n";
        }
        oss << "    ]\n";
        oss << "  },\n";

        // VM Spec
        oss << "  \"vmSpec\": {\n";
        oss << "    \"formatVersion\": " << static_cast<uint32_t>(kSfbinFormatVersion) << ",\n";
        oss << "    \"vmSpecVersion\": " << static_cast<uint32_t>(kSfbinVmSpecVersion) << ",\n";
        oss << "    \"headerSize\": " << static_cast<uint32_t>(sizeof(SfbinHeader)) << ",\n";
        oss << "    \"maxStackDepth\": " << static_cast<uint32_t>(kMaxStackDepth) << ",\n";
        oss << "    \"maxBytecodeSize\": " << static_cast<uint32_t>(kMaxBytecodeSize) << ",\n";
        oss << "    \"maxExtArgs\": " << static_cast<uint32_t>(kMaxExtArgs) << ",\n";
        oss << "    \"maxAggregateItems\": " << static_cast<uint32_t>(kMaxAggregateItems) << ",\n";
        oss << "    \"maxTotalAggregateSteps\": " << static_cast<uint32_t>(kMaxTotalAggregateSteps) << "\n";
        oss << "  },\n";

        // Enums & Action Options (100% Game.dll v1.3.1.2 empirical tables)
        oss << "  \"enums\": {\n";

        // 永久冻结的 GDSF 规范装备品质枚举（VM 与 .gdsf / .sfbin 唯一合同，严禁随游戏版本改号；
        // 游戏版本变化由 native/src/game/game_enum_bridge.cpp 屏蔽）
        constexpr EnumOpt kQuality[] = {
            {"4",  "传奇 (紫装)",             "Legendary",          "legendary"},
            {"3",  "史诗 (蓝装)",             "Epic",               "epic"},
            {"2",  "稀有 (绿装)",             "Rare",               "rare"},
            {"17", "特绿双绿 (MI DR)",        "MI Double Rare",     "mi_double_rare"},
            {"16", "双绿 (Double Rare)",      "Double Rare",        "double_rare"},
            {"1",  "魔法 (黄装)",             "Magical",            "magical"},
            {"0",  "普通 (白装)",             "Common",             "common"},
        };
        appendEnumArray(oss, "quality", kQuality, sizeof(kQuality) / sizeof(kQuality[0]), true);

        // 永久冻结的 GDSF 规范装备部位枚举（仅保留装备，严禁随游戏版本改号）
        constexpr EnumOpt kItemTypes[] = {
            {"1",  "头盔",        "Head",             "head"},
            {"2",  "项链",        "Amulet",           "amulet"},
            {"3",  "胸甲",        "Chest",            "chest"},
            {"4",  "护腿",        "Legs",             "legs"},
            {"5",  "鞋子",        "Feet",             "feet"},
            {"6",  "戒指",        "Ring",             "ring"},
            {"7",  "手套",        "Hands",            "hands"},
            {"13", "腰带",        "Waist",            "waist"},
            {"14", "护肩",        "Shoulders",        "shoulders"},
            {"15", "勋章",        "Medal",            "medal"},
            {"8",  "副手 / 盾牌", "Offhand / Shield", "offhand_or_shield"},
            {"9",  "武器 (任意)", "Weapon",           "weapon"},
        };
        appendEnumArray(oss, "item_type", kItemTypes, sizeof(kItemTypes) / sizeof(kItemTypes[0]), false);

        // 永久冻结的 GDSF 规范武器类型枚举（严禁随游戏版本改号）
        constexpr EnumOpt kWeaponTypes[] = {
            {"2",  "单手斧",     "1H Axe",         "axe_1h"},
            {"3",  "单手剑",     "1H Sword",       "sword_1h"},
            {"4",  "单手锤",     "1H Mace",        "mace_1h"},
            {"5",  "匕首",       "Dagger",         "dagger"},
            {"6",  "权杖",       "Scepter",        "scepter"},
            {"7",  "单手矛",     "Spear",          "spear_1h"},
            {"13", "单手手枪",   "1H Ranged",      "ranged_1h"},
            {"8",  "双手步枪/弩","2H Ranged",      "ranged_2h"},
            {"9",  "法杖",       "Staff",          "staff"},
            {"11", "盾牌",       "Shield",         "shield"},
            {"12", "法师副手",   "Caster Offhand", "offhand"},
            {"15", "双手斧",     "2H Axe",         "axe_2h"},
            {"16", "双手剑",     "2H Sword",       "sword_2h"},
            {"17", "双手锤",     "2H Mace",        "mace_2h"},
            {"18", "双手矛",     "2H Spear",       "spear_2h"},
        };
        appendEnumArray(oss, "weapon_type", kWeaponTypes, sizeof(kWeaponTypes) / sizeof(kWeaponTypes[0]), false);

        constexpr EnumOpt kSlots[] = {
            {"item:1",  "头盔",                  "Head",           ""},
            {"item:2",  "项链",                  "Amulet",         ""},
            {"item:3",  "胸甲",                  "Chest",          ""},
            {"item:4",  "护腿",                  "Legs",           ""},
            {"item:5",  "鞋子",                  "Feet",           ""},
            {"item:6",  "戒指",                  "Ring",           ""},
            {"item:7",  "手套",                  "Hands",          ""},
            {"item:13", "腰带",                  "Waist",          ""},
            {"item:14", "护肩",                  "Shoulders",      ""},
            {"item:15", "勋章",                  "Medal",          ""},
            {"wpn:11",  "盾牌",                  "Shield",         ""},
            {"wpn:12",  "法师副手 (法典/聚能器)", "Caster Offhand", ""},
            {"item:9",  "任意武器",              "Any Weapon",     ""},
            {"wpn:3",   "单手剑",                "1H Sword",       ""},
            {"wpn:2",   "单手斧",                "1H Axe",         ""},
            {"wpn:4",   "单手锤",                "1H Mace",        ""},
            {"wpn:5",   "匕首",                  "Dagger",         ""},
            {"wpn:6",   "权杖",                  "Scepter",        ""},
            {"wpn:13",  "单手手枪",              "1H Ranged",      ""},
            {"wpn:16",  "双手剑",                "2H Sword",       ""},
            {"wpn:15",  "双手斧",                "2H Axe",         ""},
            {"wpn:17",  "双手锤",                "2H Mace",        ""},
            {"wpn:8",   "双手步枪/弩",           "2H Ranged",      ""},
            {"wpn:9",   "法杖",                  "Staff",          ""},
        };
        appendEnumArray(oss, "slot", kSlots, sizeof(kSlots) / sizeof(kSlots[0]), false);

        constexpr EnumOpt kFlags[] = {
            {"0", "是特绿 (MI)",              "Is MI",               ""},
            {"1", "是双绿 (双稀有词缀)",      "Is Double Rare",      ""},
            {"2", "是特绿双绿 (MI Double Rare)","Is MI Double Rare", ""},
            {"3", "是套装部件",               "Is Set Item",         ""},
            {"4", "含升华词缀 (Ascended)",    "Is Ascended",         ""},
            {"5", "含宠物加成",               "Has Pet Bonus",       ""},
            {"6", "匹配当前职业专精",          "Matches Own Mastery", ""},
            {"7", "含其他职业专精",           "Has Other Mastery",   ""},
            {"8", "是双手近战武器",           "Is 2H Melee",         ""},
            {"9", "含反伤属性",               "Has Retaliation",     ""},
        };
        appendEnumArray(oss, "flag", kFlags, sizeof(kFlags) / sizeof(kFlags[0]), false);

        constexpr EnumOpt kPlayerStats[] = {
            {"char:21:0",      "进攻能力 OA (固定值)",   "Offensive Ability",          ""},
            {"char:22:0",      "进攻能力 OA (%)",        "Offensive Ability %",        ""},
            {"char:23:0",      "防御能力 DA (固定值)",   "Defensive Ability",          ""},
            {"char:24:0",      "防御能力 DA (%)",        "Defensive Ability %",        ""},
            {"char:4:0",       "生命值 (固定)",          "Life",                       ""},
            {"char:4:1",       "生命值 (%)",             "Life %",                     ""},
            {"char:5:0",       "能量值 (固定)",          "Energy",                     ""},
            {"char:5:1",       "能量值 (%)",             "Energy %",                   ""},
            {"char:15:1",      "攻击速度 (%)",           "Attack Speed %",             ""},
            {"char:16:1",      "施法速度 (%)",           "Cast Speed %",               ""},
            {"char:14:1",      "移动速度 (%)",           "Run Speed %",                ""},
            {"char:13:1",      "总速度 (%)",             "Total Speed %",              ""},
            {"char:18:1",      "移动速度上限 (%)",       "Max Run Speed %",            ""},
            {"char:19:1",      "攻击速度上限 (%)",       "Max Attack Speed %",         ""},
            {"char:20:1",      "施法速度上限 (%)",       "Max Cast Speed %",           ""},
            {"skill:1:0",      "技能冷却缩减 CDR (%)",   "Cooldown Reduction %",       ""},
            {"skill:2:0",      "技能能量消耗缩减 (%)",   "Skill Energy Cost Red %",    ""},
            {"skill:3:0",      "投射物速度 (%)",         "Projectile Speed %",         ""},
            {"skill:4:0",      "连击充能消耗缩减 (%)",   "Combo Charge Spend Red %",   ""},
            {"combat:0:20:1",  "生命偷取 ADCTH (%)",     "Life Leech %",               ""},
            {"combat:2:59:1",  "暴击伤害 (%)",           "Crit Damage %",              ""},
            {"combat:2:60:1",  "所有伤害 (%)",           "All Damage %",               ""},
            {"combat:3:38:1",  "装备护甲值 (含词缀护甲)","Armor (Base + Bonus)",       ""},
            {"combat:4:40:1",  "护甲值加成 (%)",         "Armor Bonus %",              ""},
            {"combat:4:39:1",  "护甲吸收加成 (%)",       "Armor Absorption %",         ""},
            {"combat:0:3:1",   "武器穿甲比 (%)",         "Armor Piercing %",           ""},
            {"char:17:0",      "武器基础攻速",           "Base Attack Speed",          ""},
            {"char:1:0",       "体格 (Physique)",        "Physique",                   ""},
            {"char:1:1",       "体格 (%)",               "Physique %",                 ""},
            {"char:2:0",       "灵巧 (Cunning)",         "Cunning",                    ""},
            {"char:2:1",       "灵巧 (%)",               "Cunning %",                  ""},
            {"char:3:0",       "精神 (Spirit)",          "Spirit",                     ""},
            {"char:3:1",       "精神 (%)",               "Spirit %",                   ""},
            {"char:6:0",       "每秒生命回复",           "Life Regen",                 ""},
            {"char:6:1",       "生命回复 (%)",           "Life Regen %",               ""},
            {"char:7:0",       "每秒能量回复",           "Energy Regen",               ""},
            {"char:7:1",       "能量回复 (%)",           "Energy Regen %",             ""},
            {"char:10:0",      "体质 (Constitution)",    "Constitution",               ""},
            {"char:10:1",      "体质 (%)",               "Constitution %",             ""},
            {"char:11:1",      "治疗效果提升 (%)",       "Heal Increase %",            ""},
            {"char:27:0",      "躲避近战几率 (%)",       "Dodge Melee %",              ""},
            {"char:28:0",      "偏转投射物几率 (%)",     "Deflect Projectiles %",      ""},
            {"combat:3:63:1",  "反射伤害减免 (%)",       "Reflected Damage Red %",     ""},
            {"char:26:0",      "法术吸能 (%)",           "Energy Absorption %",        ""},
            {"combat:3:55:1",  "格挡几率加成 (%)",       "Block Chance Mod %",         ""},
            {"combat:3:56:1",  "格挡伤害加成 (%)",       "Block Amount Mod %",         ""},
            {"char:25:0",      "格挡恢复缩减 (%)",       "Block Recovery Reduction %", ""},
            {"combat:0:33:2",  "固定降低目标抗性 (RR)",  "Flat Reduced Res",           ""},
            {"combat:0:32:2",  "百分比降低目标抗性",     "Reduced Target Res %",       ""},
            {"combat:0:28:2",  "降低目标伤害 (%)",       "Target Damage Red %",        ""},
            {"combat:0:30:2",  "降低目标物理伤害 (%)",   "Reduced Target Phys %",      ""},
            {"combat:0:34:2",  "百分比降目标物理抗性",   "Reduced Target Phys Res %",  ""},
            {"combat:0:25:2",  "降低目标护甲值",         "Reduced Target Armor",       ""},
            {"combat:0:23:2",  "降低目标防御能力 DA",    "Reduced Target DA",          ""},
            {"combat:0:22:2",  "降低目标进攻能力 OA",    "Reduced Target OA",          ""},
            {"combat:0:14:1",  "削减目标当前生命 (%)",   "% Reduction Enemy HP",       ""},
            {"combat:0:21:2",  "能量汲取",               "Energy Leech",               ""},
            {"combat:0:12:1",  "能量燃烧",               "Energy Burn",                ""},
            {"combat:2:42:1",  "晕眩持续时间加成 (%)",   "Stun Duration Mod %",        ""},
            {"combat:0:42:1",  "晕眩目标时长 (秒)",      "Stun Target (s)",            ""},
            {"combat:0:45:1",  "冰冻目标时长 (秒)",      "Freeze Target (s)",          ""},
            {"combat:0:53:1",  "混乱目标时长 (秒)",      "Confuse Target (s)",         ""},
            {"combat:0:16:2",  "减速目标总速 (%)",       "Slow Target Speed %",        ""},
            {"combat:0:19:2",  "减速目标移速 (%)",       "Slow Target Move %",         ""},
            {"combat:0:17:2",  "减速目标攻速 (%)",       "Slow Target Atk %",          ""},
            {"combat:0:26:2",  "目标攻击失误几率 (%)",   "Target Fumble %",            ""},
            {"combat:5:17:2",  "反伤降低目标攻速 (%)",   "Retal Slow Atk Spd %",       ""},
            {"char:53:0",      "全部属性需求降低 (%)",   "Global Req Reduction %",     ""},
            {"char:47:0",      "护甲体格需求降低 (%)",   "Armor Physique Req Red %",   ""},
            {"char:32:0",      "近战体格需求降低 (%)",   "Melee Physique Req Red %",   ""},
            {"char:33:0",      "近战灵巧需求降低 (%)",   "Melee Cunning Req Red %",    ""},
            {"char:34:0",      "近战精神需求降低 (%)",   "Melee Spirit Req Red %",     ""},
            {"char:36:0",      "远程灵巧需求降低 (%)",   "Ranged Cunning Req Red %",   ""},
            {"char:29:0",      "武器体格需求降低 (%)",   "Weapon Physique Req Red %",  ""},
            {"char:54:0",      "等级需求降低",           "Level Req Reduction",        ""},
            {"char:55:0",      "经验获取提升 (%)",       "Increased Experience %",     ""},
            {"char:57:0",      "光照半径 (%)",           "Light Radius %",             ""},
        };
        appendEnumArray(oss, "player_stat", kPlayerStats, sizeof(kPlayerStats) / sizeof(kPlayerStats[0]), false);

        constexpr EnumOpt kDamageTypes[] = {
            {"6:1",  "火焰 (Fire)",          "Fire",            ""},
            {"5:1",  "冰冷 (Cold)",          "Cold",            ""},
            {"8:1",  "闪电 (Lightning)",     "Lightning",       ""},
            {"58:1", "元素 (Elemental)",     "Elemental",       ""},
            {"2:1",  "物理 (Physical)",      "Physical",        ""},
            {"4:1",  "穿刺 (Pierce)",        "Pierce",          ""},
            {"7:1",  "酸性 (Acid)",          "Acid",            ""},
            {"9:1",  "活力 (Vitality)",      "Vitality",        ""},
            {"10:1", "混乱 (Chaos)",         "Chaos",           ""},
            {"11:1", "虚化 (Aether)",        "Aether",          ""},
            {"6:2",  "燃烧 (Burn DoT)",      "Burn DoT",        ""},
            {"5:2",  "霜燃 (Frostburn DoT)", "Frostburn DoT",   ""},
            {"8:2",  "触电 (Electrocute DoT)","Electrocute DoT",""},
            {"2:2",  "内伤 (Trauma DoT)",    "Trauma DoT",      ""},
            {"7:2",  "毒素 (Poison DoT)",    "Poison DoT",      ""},
            {"15:2", "流血 (Bleeding DoT)",  "Bleeding DoT",    ""},
            {"9:2",  "活力衰减 (Decay DoT)", "Vitality Decay",  ""},
            {"60:1", "所有伤害",             "All Damage",      ""},
            {"59:1", "暴击伤害",             "Crit Damage",     ""},
        };
        appendEnumArray(oss, "damage_type", kDamageTypes, sizeof(kDamageTypes) / sizeof(kDamageTypes[0]), false);

        constexpr EnumOpt kDamageDomains[] = {
            {"9",  "等效伤害加成% (含元素/总伤)", "Effective Damage Mod %", ""},
            {"2",  "仅单项伤害加成%",             "Offense Modifier %",     ""},
            {"11", "持续伤时长加成% (DoT Dur)",   "DoT Duration Mod %",     ""},
            {"0",  "攻击最小点伤",                "Offense Min",            ""},
            {"1",  "攻击最大点伤",                "Offense Max",            ""},
            {"6",  "反伤伤害加成%",               "Retaliation Modifier %", ""},
            {"5",  "反伤最小伤害",                "Retaliation Min",        ""},
        };
        appendEnumArray(oss, "damage_domain", kDamageDomains, sizeof(kDamageDomains) / sizeof(kDamageDomains[0]), false);

        constexpr EnumOpt kRacialTypes[] = {
            {"0",  "任意种族 (取最大值)", "Any Race (Max)",    ""},
            {"1",  "亡灵",               "Undead",            ""},
            {"2",  "兽人",               "Beastkin",          ""},
            {"3",  "虚灵",               "Aetherials",        ""},
            {"4",  "冥煞",               "Chthonics",         ""},
            {"5",  "虚灵的腐朽仆从",     "Aether Corruption", ""},
            {"7",  "邪术生物",           "Eldritch",          ""},
            {"8",  "昆虫族",             "Insectoids",        ""},
            {"9",  "人类",               "Humans",            ""},
            {"12", "野兽",               "Beasts",            ""},
        };
        appendEnumArray(oss, "racial_type", kRacialTypes, sizeof(kRacialTypes) / sizeof(kRacialTypes[0]), false);

        constexpr EnumOpt kResistTypes[] = {
            {"6",  "火焰抗性",     "Fire Res",          ""},
            {"5",  "冰冷抗性",     "Cold Res",          ""},
            {"8",  "闪电抗性",     "Lightning Res",     ""},
            {"58", "元素抗性",     "Elemental Res",     ""},
            {"7",  "毒酸抗性",     "Poison/Acid Res",   ""},
            {"4",  "穿刺抗性",     "Pierce Res",        ""},
            {"15", "流血抗性",     "Bleeding Res",      ""},
            {"9",  "活力抗性",     "Vitality Res",      ""},
            {"11", "虚化抗性",     "Aether Res",        ""},
            {"10", "混乱抗性",     "Chaos Res",         ""},
            {"2",  "物理抗性",     "Physical Res",      ""},
            {"42", "晕眩抗性",     "Stun Res",          ""},
            {"45", "冰冻抗性",     "Freeze Res",        ""},
            {"16", "减速抗性",     "Slow Res",          ""},
            {"46", "石化抗性",     "Petrify Res",       ""},
            {"44", "禁锢抗性",     "Trap Res",          ""},
            {"13", "技能打断抗性", "Disruption Res",    ""},
            {"20", "生命偷取抗性", "Life Leech Res",    ""},
            {"21", "能量汲取抗性", "Energy Leech Res",  ""},
            {"14", "生命削减抗性", "Life Red Res",      ""},
            {"54", "全控制抗性",   "Crowd Control Res", ""},
            {"60", "所有抗性",     "All Res",           ""},
            {"64", "所有抗性上限", "All Max Res",       ""},
        };
        appendEnumArray(oss, "resist_type", kResistTypes, sizeof(kResistTypes) / sizeof(kResistTypes[0]), false);

        constexpr EnumOpt kResistDomains[] = {
            {"8",  "等效抗性% (含元素/全抗)",   "Effective Resistance %",  ""},
            {"3",  "仅单项抗性%",               "Defense / Resistance",    ""},
            {"10", "等效抗性上限% (含全抗上限)", "Effective Max Res Cap %", ""},
            {"7",  "仅单项抗性上限%",           "Max Resistance Cap %",    ""},
            {"12", "缩短所受持续伤时长%",       "Reduced DoT Duration %",  ""},
        };
        appendEnumArray(oss, "resist_domain", kResistDomains, sizeof(kResistDomains) / sizeof(kResistDomains[0]), false);

        constexpr EnumOpt kShieldStats[] = {
            {"shield:0",      "盾牌格挡几率 (%)",      "Block Chance %",             ""},
            {"shield:1",      "盾牌格挡伤害值",        "Damage Blocked",             ""},
            {"shield:2",      "盾牌格挡吸收",          "Block Absorption",           ""},
            {"shield:3",      "盾牌格挡恢复时间 (ms)", "Block Recovery (ms)",        ""},
            {"char:25:0",     "格挡恢复缩减 (%)",      "Block Recovery Reduction %", ""},
            {"combat:3:55:1", "格挡几率加成 (%)",      "Block Chance Mod %",         ""},
            {"combat:3:56:1", "格挡伤害加成 (%)",      "Block Amount Mod %",         ""},
        };
        appendEnumArray(oss, "shield_stat", kShieldStats, sizeof(kShieldStats) / sizeof(kShieldStats[0]), false);

        constexpr EnumOpt kConvTypes[] = {
            {"2",  "物理 (Physical)",  "Physical",  ""},
            {"4",  "穿刺 (Pierce)",    "Pierce",    ""},
            {"6",  "火焰 (Fire)",      "Fire",      ""},
            {"5",  "冰冷 (Cold)",      "Cold",      ""},
            {"8",  "闪电 (Lightning)", "Lightning", ""},
            {"58", "元素 (Elemental)", "Elemental", ""},
            {"7",  "毒酸 (Acid/Poison)","Acid",     ""},
            {"9",  "活力 (Vitality)",  "Vitality",  ""},
            {"10", "混乱 (Chaos)",     "Chaos",     ""},
            {"11", "虚化 (Aether)",    "Aether",    ""},
        };
        appendEnumArray(oss, "conv_type", kConvTypes, sizeof(kConvTypes) / sizeof(kConvTypes[0]), false);

        constexpr EnumOpt kPetStats[] = {
            {"pcombat:2:60:1", "宠物所有伤害 (%)",    "Pet All Damage %",     ""},
            {"pcombat:2:59:1", "宠物暴击伤害 (%)",    "Pet Crit Damage %",    ""},
            {"pchar:22:0",     "宠物进攻能力 OA (%)", "Pet OA %",             ""},
            {"pchar:21:0",     "宠物进攻能力 OA (固定)","Pet OA",             ""},
            {"pchar:24:0",     "宠物防御能力 DA (%)", "Pet DA %",             ""},
            {"pchar:23:0",     "宠物防御能力 DA (固定)","Pet DA",             ""},
            {"pchar:4:1",      "宠物生命值 (%)",      "Pet Life %",           ""},
            {"pchar:4:0",      "宠物生命值 (固定)",   "Pet Life",             ""},
            {"pchar:15:1",     "宠物攻击速度 (%)",    "Pet Attack Speed %",   ""},
            {"pchar:16:1",     "宠物施法速度 (%)",    "Pet Cast Speed %",     ""},
            {"pchar:13:1",     "宠物总速度 (%)",      "Pet Total Speed %",    ""},
            {"pchar:14:1",     "宠物移动速度 (%)",    "Pet Move Speed %",     ""},
            {"pcombat:4:40:1", "宠物护甲加成 (%)",    "Pet Armor Bonus %",    ""},
            {"pcombat:9:6:1",  "宠物火焰伤害 (%)",    "Pet Fire Dmg %",       ""},
            {"pcombat:9:5:1",  "宠物冰冷伤害 (%)",    "Pet Cold Dmg %",       ""},
            {"pcombat:9:8:1",  "宠物闪电伤害 (%)",    "Pet Lightning Dmg %",  ""},
            {"pcombat:9:58:1", "宠物元素伤害 (%)",    "Pet Elemental Dmg %",  ""},
            {"pcombat:9:7:1",  "宠物毒酸伤害 (%)",    "Pet Acid Dmg %",       ""},
            {"pcombat:9:9:1",  "宠物活力伤害 (%)",    "Pet Vitality Dmg %",   ""},
            {"pcombat:9:10:1", "宠物混乱伤害 (%)",    "Pet Chaos Dmg %",      ""},
            {"pcombat:9:11:1", "宠物虚化伤害 (%)",    "Pet Aether Dmg %",     ""},
            {"pcombat:9:2:1",  "宠物物理伤害 (%)",    "Pet Physical Dmg %",   ""},
            {"pcombat:9:15:2", "宠物流血伤害 (%)",    "Pet Bleeding Dmg %",   ""},
            {"pcombat:9:6:2",  "宠物燃烧伤害 (%)",    "Pet Burn Dmg %",       ""},
            {"pcombat:9:5:2",  "宠物霜燃伤害 (%)",    "Pet Frostburn Dmg %",  ""},
            {"pcombat:9:8:2",  "宠物触电伤害 (%)",    "Pet Electrocute Dmg %",""},
            {"pcombat:9:2:2",  "宠物内伤伤害 (%)",    "Pet Trauma Dmg %",     ""},
            {"pcombat:9:7:2",  "宠物毒素伤害 (%)",    "Pet Poison DoT Dmg %", ""},
            {"pcombat:9:9:2",  "宠物活力衰减 (%)",    "Pet Decay Dmg %",      ""},
            {"pcombat:11:15:2","宠物流血时长 (%)",    "Pet Bleeding Dur %",   ""},
            {"pcombat:11:7:2", "宠物毒素时长 (%)",    "Pet Poison Dur %",     ""},
            {"pcombat:0:10:1", "宠物混乱点伤",        "Pet Flat Chaos",       ""},
            {"pcombat:0:9:1",  "宠物活力点伤",        "Pet Flat Vitality",    ""},
            {"pcombat:0:58:1", "宠物元素点伤",        "Pet Flat Elemental",   ""},
            {"pcombat:0:15:2", "宠物流血点伤",        "Pet Flat Bleeding",    ""},
            {"pcombat:0:7:1",  "宠物毒酸点伤",        "Pet Flat Acid",        ""},
            {"pcombat:0:5:1",  "宠物冰冷点伤",        "Pet Flat Cold",        ""},
            {"pcombat:0:6:1",  "宠物火焰点伤",        "Pet Flat Fire",        ""},
            {"pcombat:0:11:1", "宠物虚化点伤",        "Pet Flat Aether",      ""},
            {"pcombat:0:2:1",  "宠物物理点伤",        "Pet Flat Physical",    ""},
            {"pcombat:0:8:1",  "宠物闪电点伤",        "Pet Flat Lightning",   ""},
            {"pcombat:6:60:1", "宠物所有反伤 (%)",    "Pet All Retaliation %",""},
            {"pcombat:5:7:1",  "宠物毒酸反伤",        "Pet Acid Retaliation", ""},
        };
        appendEnumArray(oss, "pet_stat", kPetStats, sizeof(kPetStats) / sizeof(kPetStats[0]), false);

        constexpr EnumOpt kPetResists[] = {
            {"42", "宠物晕眩抗性",     "Pet Stun Res",      ""},
            {"45", "宠物冰冻抗性",     "Pet Freeze Res",    ""},
            {"2",  "宠物物理抗性",     "Pet Physical Res",  ""},
            {"16", "宠物减速抗性",     "Pet Slow Res",      ""},
            {"46", "宠物石化抗性",     "Pet Petrify Res",   ""},
            {"44", "宠物禁锢抗性",     "Pet Trap Res",      ""},
            {"54", "宠物全控抗性",     "Pet CC Res",        ""},
            {"51", "宠物策反免疫抗性", "Pet Convert Res",   ""},
            {"14", "宠物生命削减抗性", "Pet Life Red Res",  ""},
            {"4",  "宠物穿刺抗性",     "Pet Pierce Res",    ""},
            {"15", "宠物流血抗性",     "Pet Bleeding Res",  ""},
            {"6",  "宠物火焰抗性",     "Pet Fire Res",      ""},
            {"5",  "宠物冰冷抗性",     "Pet Cold Res",      ""},
            {"8",  "宠物闪电抗性",     "Pet Lightning Res", ""},
            {"7",  "宠物毒酸抗性",     "Pet Poison Res",    ""},
            {"9",  "宠物活力抗性",     "Pet Vitality Res",  ""},
            {"11", "宠物虚化抗性",     "Pet Aether Res",    ""},
            {"10", "宠物混乱抗性",     "Pet Chaos Res",     ""},
            {"58", "宠物元素抗性",     "Pet Elemental Res", ""},
        };
        appendEnumArray(oss, "pet_resist", kPetResists, sizeof(kPetResists) / sizeof(kPetResists[0]), false);

        constexpr EnumOpt kVis[] = {
            {"0", "交由原版过滤", "Vanilla", "vanilla"},
            {"1", "强制显示",     "Show",    "show"},
            {"2", "强制隐藏",     "Hide",    "hide"},
        };
        appendEnumArray(oss, "visibility", kVis, sizeof(kVis) / sizeof(kVis[0]), false);

        constexpr EnumOpt kBeam[] = {
            {"0", "默认光柱",     "Keep",           "keep"},
            {"1", "无光柱",       "None",           "none"},
            {"2", "史诗蓝光柱",   "Epic",           "epic"},
            {"3", "传奇紫光柱",   "Legendary",      "legendary"},
            {"4", "双绿光柱",     "Double Rare",    "double_rare"},
            {"5", "特绿双绿光柱", "MI Double Rare", "mi_dr"},
            {"6", "升华双绿光柱", "Ascended DR",    "ascended"},
        };
        appendEnumArray(oss, "beam", kBeam, sizeof(kBeam) / sizeof(kBeam[0]), false);

        constexpr EnumOpt kMinimap[] = {
            {"0", "默认图标",     "Keep",           "keep"},
            {"1", "无图标",       "None",           "none"},
            {"2", "史诗蓝星",     "Epic",           "epic"},
            {"3", "传奇紫星",     "Legendary",      "legendary"},
            {"4", "双绿星标",     "Double Rare",    "double_rare"},
            {"5", "特绿双绿星标", "MI Double Rare", "mi_dr"},
        };
        appendEnumArray(oss, "minimap", kMinimap, sizeof(kMinimap) / sizeof(kMinimap[0]), false);

        constexpr EnumOpt kSound[] = {
            {"0", "默认音效",     "Keep",           "keep"},
            {"1", "静音",         "Mute",           "mute"},
            {"2", "传奇音效",     "Legendary",      "legendary"},
            {"3", "双绿音效",     "Double Rare",    "double_rare"},
            {"4", "特绿双绿音效", "MI Double Rare", "mi_dr"},
        };
        appendEnumArray(oss, "sound", kSound, sizeof(kSound) / sizeof(kSound[0]), false);

        oss << "\n  },\n";

        // Properties array generated from getBuiltinPropDescriptors()
        const auto& props = getBuiltinPropDescriptors();
        oss << "  \"properties\": [\n";
        for (size_t i = 0; i < props.size(); ++i) {
            const auto& p = props[i];
            oss << "    {\"key\": \"" << jsonEscapeUtf8(p.key.c_str())
                << "\", \"valueType\": \"" << jsonEscapeUtf8(p.valueType.c_str())
                << "\", \"binding\": \"" << bindingKindName(p.binding)
                << "\", \"a\": " << p.a
                << ", \"b\": " << p.b
                << ", \"c\": " << p.c
                << ", \"labelZh\": \"" << jsonEscapeUtf8(p.labelZh.c_str())
                << "\", \"labelEn\": \"" << jsonEscapeUtf8(p.labelEn.c_str())
                << "\", \"group\": \"" << jsonEscapeUtf8(p.group.c_str()) << "\"";
            if (!p.enumRef.empty()) {
                oss << ", \"enumRef\": \"" << jsonEscapeUtf8(p.enumRef.c_str()) << "\"";
            }
            oss << "}" << (i + 1 < props.size() ? "," : "") << "\n";
        }
        oss << "  ],\n";

        // 标准外部能力契约（由 GDSuperFilter.dll 统一定义，Blockly/编译器只依赖本契约，与具体仓库工具解耦）
        // 任何第三方仓库工具（GDIB / GDIA / GDStash / 自定义工具）只需按 gdsf_ext_abi.h 实现 providerId="stash"，
        // 即可零修改直接运行所有既有 .gdsf / .sfbin 规则。
        const GdsfExtArgOptionDesc kStashScopeOpts[] = {
            {"当前模式 (普通/专家)", "0"},
            {"全部模式合计",         "1"},
        };
        const GdsfExtArgOptionDesc kStashMatchOpts[] = {
            {"同底材 (紫装/蓝装同名)", "0"},
            {"同底材且同前后缀",       "1"},
        };
        const GdsfExtArgDesc kStashQueryArgs[] = {
            {"scope",      "统计范围", GDSF_VAL_INT32, "0", 2, kStashScopeOpts},
            {"match_mode", "匹配口径", GDSF_VAL_INT32, "0", 2, kStashMatchOpts},
        };
        const GdsfExtFnDesc kStashFunctions[] = {
            {
                "count_same_base",
                "仓库中同名/同底材装备数量",
                "查询当前掉落装备在外部仓库（如 GDIB 或任意兼容标准 stash 契约的仓库工具）中的库存件数，例如 < 5 时显示光柱",
                "外部仓库",
                285,
                GDSF_VAL_INT32,
                2,
                kStashQueryArgs,
                nullptr,
                nullptr,
            },
        };
        const GdsfExtCollectionDesc kStashCollections[] = {
            {
                "same_base",
                "仓库中同名/同底材装备集合",
                "遍历外部仓库中与当前掉落装备相同底材（或相同前后缀）的全部装备，支持任意属性与公式极值比较（如 OA+DA > 仓库最大值）",
                "外部仓库",
                285,
                2,
                kStashQueryArgs,
                nullptr,
                nullptr,
            },
        };
        const GdsfProviderDesc kStandardStashContract = {
            sizeof(GdsfProviderDesc),
            GDSF_EXT_ABI_VERSION,
            "stash",
            "外部仓库 (标准接口)",
            "1.0.0",
            "GDSF 标准外部仓库能力契约（GDIB 等兼容工具在游戏内自动接入，未安装时保守跳过）",
            nullptr,
            1,
            kStashFunctions,
            1,
            kStashCollections,
            nullptr,
        };
        oss << "  \"standardProviders\": [\n"
            << "    " << serializeProviderDescToJson(kStandardStashContract) << "\n"
            << "  ]\n";
        oss << "}\n";
        return oss.str();
    }();
    return cached;
}

namespace {

void appendArgsJson(std::ostringstream& oss, const GdsfExtArgDesc* args, uint32_t argc) {
    oss << "[";
    for (uint32_t i = 0; i < argc; ++i) {
        if (i > 0) oss << ",";
        const auto& a = args[i];
        const char* aname = (a.name && a.name[0]) ? a.name : "arg";
        oss << "{\"name\":\"" << jsonEscapeUtf8(aname) << "\"";
        if (a.displayName && a.displayName[0]) {
            oss << ",\"displayName\":\"" << jsonEscapeUtf8(a.displayName) << "\"";
        }
        oss << ",\"type\":\"" << valTypeName(a.type) << "\"";
        if (a.defaultJson && a.defaultJson[0]) {
            oss << ",\"default\":" << a.defaultJson;
        }
        if (a.optionCount > 0 && a.options) {
            oss << ",\"options\":[";
            for (uint32_t j = 0; j < a.optionCount; ++j) {
                if (j > 0) oss << ",";
                const char* olbl = a.options[j].label ? a.options[j].label : "";
                const char* oval = (a.options[j].valueJson && a.options[j].valueJson[0]) ? a.options[j].valueJson : "0";
                oss << "{\"label\":\"" << jsonEscapeUtf8(olbl) << "\",\"value\":" << oval << "}";
            }
            oss << "]";
        }
        oss << "}";
    }
    oss << "]";
}

}  // namespace

std::string serializeProviderDescToJson(const GdsfProviderDesc& d) {
    std::ostringstream oss;
    const char* pid = d.providerId ? d.providerId : "";
    const char* disp = (d.displayName && d.displayName[0]) ? d.displayName : pid;
    const char* ver = d.version ? d.version : "1.0.0";
    const char* desc = d.description ? d.description : "";

    oss << "{";
    oss << "\"schemaVersion\":3,";
    oss << "\"abiVersion\":" << d.abiVersion << ",";
    oss << "\"providerId\":\"" << jsonEscapeUtf8(pid) << "\",";
    oss << "\"displayName\":\"" << jsonEscapeUtf8(disp) << "\",";
    oss << "\"version\":\"" << jsonEscapeUtf8(ver) << "\",";
    oss << "\"description\":\"" << jsonEscapeUtf8(desc) << "\",";
    oss << "\"functions\":[";

    bool firstFn = true;
    for (uint32_t i = 0; i < d.functionCount && d.functions; ++i) {
        const auto& fn = d.functions[i];
        if (!fn.name || !fn.name[0]) continue;
        if (!firstFn) oss << ",";
        firstFn = false;
        const char* fdisp = (fn.displayName && fn.displayName[0]) ? fn.displayName : fn.name;
        const char* fdesc = fn.description ? fn.description : "";
        const char* fcat  = fn.category ? fn.category : "";
        const int32_t col = fn.colour > 0 ? fn.colour : 285;
        oss << "{\"name\":\"" << jsonEscapeUtf8(fn.name) << "\","
            << "\"displayName\":\"" << jsonEscapeUtf8(fdisp) << "\","
            << "\"description\":\"" << jsonEscapeUtf8(fdesc) << "\","
            << "\"returnType\":\"" << valTypeName(fn.returnType) << "\","
            << "\"args\":";
        appendArgsJson(oss, fn.args, fn.argc);
        oss << ",\"blockly\":{\"category\":\"" << jsonEscapeUtf8(fcat)
            << "\",\"colour\":" << col
            << ",\"tooltip\":\"" << jsonEscapeUtf8(fdesc) << "\"}}";
    }
    for (uint32_t i = 0; i < d.collectionCount && d.collections; ++i) {
        const auto& col = d.collections[i];
        if (!col.name || !col.name[0]) continue;
        if (!firstFn) oss << ",";
        firstFn = false;
        const char* cdisp = (col.displayName && col.displayName[0]) ? col.displayName : col.name;
        const char* cdesc = col.description ? col.description : "";
        const char* ccat  = col.category ? col.category : "";
        const int32_t hue = col.colour > 0 ? col.colour : 285;
        oss << "{\"name\":\"" << jsonEscapeUtf8(col.name) << "\","
            << "\"displayName\":\"" << jsonEscapeUtf8(cdisp) << "\","
            << "\"description\":\"" << jsonEscapeUtf8(cdesc) << "\","
            << "\"returnType\":\"collection\","
            << "\"args\":";
        appendArgsJson(oss, col.args, col.argc);
        oss << ",\"blockly\":{\"category\":\"" << jsonEscapeUtf8(ccat)
            << "\",\"colour\":" << hue
            << ",\"tooltip\":\"" << jsonEscapeUtf8(cdesc) << "\"}}";
    }

    oss << "]}";
    return oss.str();
}

namespace {

bool eqIgnoreCaseAscii(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

const std::unordered_map<std::string, std::vector<SchemaEnumItem>>& getParsedIntEnums() {
    static const std::unordered_map<std::string, std::vector<SchemaEnumItem>> cache = []() {
        std::unordered_map<std::string, std::vector<SchemaEnumItem>> map;
        JVal root;
        if (!parseMiniJson(getRuntimeSchemaJson(), root)) return map;
        const JVal* enums = root.get("enums");
        if (!enums || enums->kind != JVal::Kind::Object) return map;
        for (const auto& kv : enums->obj) {
            if (kv.second.kind != JVal::Kind::Array) continue;
            std::vector<SchemaEnumItem> list;
            for (const auto& item : kv.second.arr) {
                const JVal* v = item.get("value");
                if (!v || v->kind != JVal::Kind::String || v->str.empty()) continue;
                char* end = nullptr;
                long id = std::strtol(v->str.c_str(), &end, 10);
                if (!end || *end != '\0') continue;
                SchemaEnumItem opt;
                opt.id = static_cast<int32_t>(id);
                if (const JVal* zh = item.get("labelZh")) opt.labelZh = zh->asStr();
                if (const JVal* en = item.get("labelEn")) opt.labelEn = en->asStr();
                if (const JVal* kw = item.get("keyword")) opt.keyword = kw->asStr();
                list.push_back(std::move(opt));
            }
            if (!list.empty()) {
                map[kv.first] = std::move(list);
            }
        }
        return map;
    }();
    return cache;
}

}  // namespace

const std::vector<SchemaEnumItem>& getSchemaIntEnum(const char* enumName) {
    static const std::vector<SchemaEnumItem> kEmpty;
    if (!enumName) return kEmpty;
    const auto& all = getParsedIntEnums();
    auto it = all.find(enumName);
    return it == all.end() ? kEmpty : it->second;
}

int32_t findSchemaEnumIdByKeyword(const char* enumName, const std::string& keyword) {
    if (keyword.empty()) return -1;
    for (const auto& opt : getSchemaIntEnum(enumName)) {
        if (!opt.keyword.empty() && eqIgnoreCaseAscii(opt.keyword, keyword)) {
            return opt.id;
        }
    }
    return -1;
}

std::string getSchemaEnumKeyword(const char* enumName, int32_t id) {
    for (const auto& opt : getSchemaIntEnum(enumName)) {
        if (opt.id == id && !opt.keyword.empty()) {
            return opt.keyword;
        }
    }
    return {};
}

bool isValidSchemaEnumId(const char* enumName, int32_t id) {
    for (const auto& opt : getSchemaIntEnum(enumName)) {
        if (opt.id == id) return true;
    }
    return false;
}

bool resolveExprEnumKeyword(const std::string& keyword, int32_t& outCanonicalId) {
    static const char* kExprEnumTables[] = {"quality", "item_type", "weapon_type"};
    for (const char* tbl : kExprEnumTables) {
        const int32_t id = findSchemaEnumIdByKeyword(tbl, keyword);
        if (id >= 0) {
            outCanonicalId = id;
            return true;
        }
    }
    return false;
}

}  // namespace vm
}  // namespace gdsf
