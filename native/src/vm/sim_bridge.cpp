#include "vm/sim_bridge.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "gdsf_ext_abi.h"
#include "vm/ext_registry.h"
#include "vm/mini_json.h"
#include "vm/runtime_schema.h"
#include "vm/verifier.h"
#include "vm/vm.h"

namespace gdsf {
namespace vm {
namespace {

// ---- 模拟装备数据模型 ----

struct SimItemModel {
    int32_t classification = 4;
    int32_t dropClassification = 4;
    int32_t itemType = 0;
    int32_t weaponType = 0;
    int32_t itemLevel = 94;
    int32_t reqLevel = 94;
    bool    flags[10] = {};
    std::string baseRecord;
    std::string prefixRecord;
    std::string suffixRecord;
    std::string setRecord;
    std::string ascendantRecord;

    std::map<uint32_t, float> charStats;      // (attr<<8)|mode
    std::map<uint32_t, float> combatStats;    // (dom<<16)|(ct<<8)|dt
    std::map<uint32_t, float> skillStats;     // (st<<8)|isMod
    float shieldStats[4] = {};
    std::map<uint32_t, float> petCharStats;
    std::map<uint32_t, float> petCombatStats;
    std::map<uint32_t, float> conversions;    // (scope<<16)|(from<<8)|to
    std::map<uint32_t, float> racialDamage;   // raceId -> pctDamage
    int32_t allSkillAugment = 0;
    std::unordered_map<std::string, int32_t> masteryAugments;
    std::unordered_map<std::string, int32_t> skillAugments;
    std::set<std::string> skillModifiers;

    struct DynVal {
        GdsfExtValType tag = GDSF_VAL_UNKNOWN;
        bool b = false;
        double num = 0.0;
        std::string str;
    };
    std::unordered_map<uint64_t, DynVal> dynamicProps;

    static bool parsePairKey(const std::string& k, uint32_t& a, uint32_t& b) {
        const size_t c = k.find(':');
        if (c == std::string::npos) return false;
        a = static_cast<uint32_t>(std::strtoul(k.c_str(), nullptr, 10));
        b = static_cast<uint32_t>(std::strtoul(k.c_str() + c + 1, nullptr, 10));
        return true;
    }
    static bool parseTripleKey(const std::string& k, uint32_t& a, uint32_t& b, uint32_t& c) {
        const size_t c1 = k.find(':');
        if (c1 == std::string::npos) return false;
        const size_t c2 = k.find(':', c1 + 1);
        if (c2 == std::string::npos) return false;
        a = static_cast<uint32_t>(std::strtoul(k.c_str(), nullptr, 10));
        b = static_cast<uint32_t>(std::strtoul(k.c_str() + c1 + 1, nullptr, 10));
        c = static_cast<uint32_t>(std::strtoul(k.c_str() + c2 + 1, nullptr, 10));
        return true;
    }

    static DynVal toDynVal(const JVal& v) {
        DynVal d;
        if (v.kind == JVal::Kind::Bool) { d.tag = GDSF_VAL_BOOL; d.b = v.b; }
        else if (v.kind == JVal::Kind::Number && std::isfinite(v.num)) { d.tag = GDSF_VAL_FLOAT64; d.num = v.num; }
        else if (v.kind == JVal::Kind::String) { d.tag = GDSF_VAL_STRING; d.str = v.str; }
        else { d.tag = GDSF_VAL_UNKNOWN; }
        return d;
    }

    static SimItemModel fromJson(const JVal& root) {
        SimItemModel m;
        if (auto* v = root.get("classification"))     m.classification = v->asI32(4);
        if (auto* v = root.get("dropClassification")) m.dropClassification = v->asI32(m.classification);
        if (auto* v = root.get("itemType"))           m.itemType = v->asI32(0);
        if (auto* v = root.get("weaponType"))         m.weaponType = v->asI32(0);
        if (auto* v = root.get("itemLevel"))          m.itemLevel = v->asI32(94);
        if (auto* v = root.get("reqLevel"))           m.reqLevel = v->asI32(94);
        if (auto* v = root.get("flags"); v && v->kind == JVal::Kind::Array) {
            for (size_t i = 0; i < v->arr.size() && i < 10; ++i) m.flags[i] = v->arr[i].asBool(false);
        }
        if (auto* v = root.get("baseRecord"))      m.baseRecord = normalizeRecordPath(v->asStr());
        if (auto* v = root.get("prefixRecord"))    m.prefixRecord = normalizeRecordPath(v->asStr());
        if (auto* v = root.get("suffixRecord"))    m.suffixRecord = normalizeRecordPath(v->asStr());
        if (auto* v = root.get("setRecord"))       m.setRecord = normalizeRecordPath(v->asStr());
        if (auto* v = root.get("ascendantRecord")) m.ascendantRecord = normalizeRecordPath(v->asStr());

        auto loadPair = [](const JVal* o, std::map<uint32_t, float>& dst) {
            if (!o || o->kind != JVal::Kind::Object) return;
            for (const auto& kv : o->obj) {
                uint32_t a = 0, b = 0;
                if (parsePairKey(kv.first, a, b)) dst[(a << 8) | b] = static_cast<float>(kv.second.asNum(0.0));
            }
        };
        auto loadTriple = [](const JVal* o, std::map<uint32_t, float>& dst) {
            if (!o || o->kind != JVal::Kind::Object) return;
            for (const auto& kv : o->obj) {
                uint32_t a = 0, b = 0, c = 0;
                if (parseTripleKey(kv.first, a, b, c)) dst[(a << 16) | (b << 8) | c] = static_cast<float>(kv.second.asNum(0.0));
            }
        };
        loadPair(root.get("charStats"), m.charStats);
        loadTriple(root.get("combatStats"), m.combatStats);
        loadPair(root.get("skillStats"), m.skillStats);
        if (auto* v = root.get("shieldStats"); v && v->kind == JVal::Kind::Array) {
            for (size_t i = 0; i < v->arr.size() && i < 4; ++i) m.shieldStats[i] = static_cast<float>(v->arr[i].asNum(0.0));
        }
        loadPair(root.get("petCharStats"), m.petCharStats);
        loadTriple(root.get("petCombatStats"), m.petCombatStats);
        loadTriple(root.get("conversions"), m.conversions);
        if (auto* v = root.get("racialDamage"); v && v->kind == JVal::Kind::Object) {
            for (const auto& kv : v->obj) {
                uint32_t rid = static_cast<uint32_t>(std::strtoul(kv.first.c_str(), nullptr, 10));
                m.racialDamage[rid] = static_cast<float>(kv.second.asNum(0.0));
            }
        }
        if (auto* v = root.get("allSkillAugment")) m.allSkillAugment = v->asI32(0);

        if (auto* v = root.get("masteryAugments"); v && v->kind == JVal::Kind::Object) {
            for (const auto& kv : v->obj) m.masteryAugments[normalizeRecordPath(kv.first)] = kv.second.asI32(0);
        }
        if (auto* v = root.get("skillAugments"); v && v->kind == JVal::Kind::Object) {
            for (const auto& kv : v->obj) m.skillAugments[normalizeRecordPath(kv.first)] = kv.second.asI32(0);
        }
        if (auto* v = root.get("skillModifiers"); v && v->kind == JVal::Kind::Array) {
            for (const auto& x : v->arr) m.skillModifiers.insert(normalizeRecordPath(x.asStr()));
        }
        if (auto* v = root.get("mockDynamicProps"); v && v->kind == JVal::Kind::Object) {
            for (const auto& kv : v->obj) m.dynamicProps[fnv1a64(kv.first)] = toDynVal(kv.second);
        }
        // 支持直接通过权威 Schema 属性键赋值（如 "oa": 80, "res.fire": 35, "pet.dmg_all": 40），
        // 彻底消除桌面端模拟器对底层数字元组的硬编码依赖。
        if (auto* v = root.get("propStats"); v && v->kind == JVal::Kind::Object) {
            static const std::unordered_map<std::string, const PropDescriptor*> kPropByKey = []() {
                std::unordered_map<std::string, const PropDescriptor*> idx;
                for (const auto& p : getBuiltinPropDescriptors()) idx[p.key] = &p;
                return idx;
            }();
            for (const auto& kv : v->obj) {
                auto it = kPropByKey.find(kv.first);
                if (it == kPropByKey.end()) {
                    m.dynamicProps[fnv1a64(kv.first)] = toDynVal(kv.second);
                    continue;
                }
                const PropDescriptor& p = *it->second;
                const float fv = static_cast<float>(kv.second.asNum(0.0));
                switch (p.binding) {
                    case PropBindingKind::ITEM_CLASS:  m.classification = kv.second.asI32(4); break;
                    case PropBindingKind::DROP_CLASS:  m.dropClassification = kv.second.asI32(4); break;
                    case PropBindingKind::ITEM_TYPE:   m.itemType = kv.second.asI32(0); break;
                    case PropBindingKind::WEAPON_TYPE: m.weaponType = kv.second.asI32(0); break;
                    case PropBindingKind::ITEM_LEVEL:  m.itemLevel = kv.second.asI32(94); break;
                    case PropBindingKind::REQ_LEVEL:   m.reqLevel = kv.second.asI32(94); break;
                    case PropBindingKind::FLAG:
                        if (p.a < 10) m.flags[p.a] = kv.second.asBool(fv != 0.0f);
                        break;
                    case PropBindingKind::CHAR_STAT:
                        m.charStats[(p.a << 8) | p.b] = fv;
                        break;
                    case PropBindingKind::COMBAT_STAT: {
                        // 若属性指向等效域(8/9/10)，同时写入对应基础域(3/2/7)以确保直查与等效查一致
                        uint32_t dom = p.a;
                        if (dom == 8) dom = 3;
                        else if (dom == 9) dom = 2;
                        else if (dom == 10) dom = 7;
                        m.combatStats[(dom << 16) | (p.b << 8) | p.c] = fv;
                        break;
                    }
                    case PropBindingKind::SKILL_STAT:
                        m.skillStats[(p.a << 8) | p.b] = fv;
                        break;
                    case PropBindingKind::SHIELD_STAT:
                        if (p.a < 4) m.shieldStats[p.a] = fv;
                        break;
                    case PropBindingKind::PET_CHAR:
                        m.petCharStats[(p.a << 8) | p.b] = fv;
                        if (fv != 0.0f) m.flags[5] = true;
                        break;
                    case PropBindingKind::PET_COMBAT: {
                        uint32_t dom = p.a;
                        if (dom == 8) dom = 3;
                        else if (dom == 9) dom = 2;
                        else if (dom == 10) dom = 7;
                        m.petCombatStats[(dom << 16) | (p.b << 8) | p.c] = fv;
                        if (fv != 0.0f) m.flags[5] = true;
                        break;
                    }
                    case PropBindingKind::CONVERSION:
                        m.conversions[(p.a << 16) | (p.b << 8) | p.c] = fv;
                        break;
                    case PropBindingKind::ALL_SKILLS:
                        m.allSkillAugment = kv.second.asI32(0);
                        break;
                    case PropBindingKind::RACIAL_DMG:
                        m.racialDamage[p.a] = fv;
                        break;
                }
            }
        }
        return m;
    }

    static float readCombatEffective(const std::map<uint32_t, float>& map, uint8_t dom, uint8_t ct, uint8_t dt) {
        auto get = [&](uint8_t d, uint8_t c, uint8_t t) -> float {
            auto it = map.find((static_cast<uint32_t>(d) << 16) | (static_cast<uint32_t>(c) << 8) | t);
            return it == map.end() ? 0.0f : it->second;
        };
        auto isElem = [](uint8_t t) { return t == 5 || t == 6 || t == 8; };
        auto isStdRes = [](uint8_t t) {
            return t == 2 || t == 4 || t == 5 || t == 6 || t == 7 || t == 8 || t == 9 || t == 10 || t == 11 || t == 15;
        };
        const uint32_t directKey = (static_cast<uint32_t>(dom) << 16) | (static_cast<uint32_t>(ct) << 8) | dt;
        auto dit = map.find(directKey);
        if (dit != map.end()) return dit->second;

        if (dom == 8) {
            float sum = get(3, ct, dt);
            if (ct != 58 && isElem(ct)) sum += get(3, 58, 1);
            if (ct != 60 && isStdRes(ct)) sum += get(3, 60, 1);
            return sum;
        }
        if (dom == 9) {
            float sum = get(2, ct, dt);
            if (ct != 58 && dt == 1 && isElem(ct)) sum += get(2, 58, 1);
            if (ct != 60 && ct != 59) sum += get(2, 60, 1);
            return sum;
        }
        if (dom == 10) {
            float sum = get(7, ct, dt);
            if (ct != 64 && isStdRes(ct)) sum += get(7, 64, 1);
            return sum;
        }
        return 0.0f;
    }

    void fillView(GdsfItemViewV1& v) const {
        std::memset(&v, 0, sizeof(v));
        v.structSize = sizeof(GdsfItemViewV1);
        v.classification = classification;
        v.dropClassification = dropClassification;
        v.itemLevel = itemLevel;
        v.reqLevel = reqLevel;
        v.itemType = itemType;
        v.weaponType = weaponType;
        v.isMI = flags[0] ? 1 : 0;
        v.isSet = flags[3] ? 1 : 0;
        v.isAscended = flags[4] ? 1 : 0;
        v.baseRecord = baseRecord.c_str();
        v.prefixRecord = prefixRecord.c_str();
        v.suffixRecord = suffixRecord.c_str();
        v.setRecord = setRecord.c_str();
        v.modName = "";
    }
};

class SimItemDataSource final : public IItemDataSource {
public:
    SimItemDataSource(const SimItemModel& m, VmExecStats* stats) : m_(m), stats_(stats) {}

    int32_t getClassification() override { return m_.classification; }
    int32_t getDropClassification() override { return m_.dropClassification; }
    int32_t getItemType() override { return m_.itemType; }
    int32_t getWeaponType() override { return m_.weaponType; }
    int32_t getItemLevel() override { return m_.itemLevel; }
    int32_t getReqLevel() override { return m_.reqLevel; }
    bool hasFlag(ItemFlag f) override {
        const auto id = static_cast<size_t>(f);
        return id < 10 ? m_.flags[id] : false;
    }
    std::string_view getRecordPath(RecordKind k) override {
        switch (k) {
            case RecordKind::BASE:      return m_.baseRecord;
            case RecordKind::PREFIX:    return m_.prefixRecord;
            case RecordKind::SUFFIX:    return m_.suffixRecord;
            case RecordKind::SET:       return m_.setRecord;
            case RecordKind::ASCENDANT: return m_.ascendantRecord;
            default:                    return {};
        }
    }
    float getCharStat(uint8_t attr, uint8_t mode) override {
        if (stats_) ++stats_->statReads;
        auto it = m_.charStats.find((static_cast<uint32_t>(attr) << 8) | mode);
        return it == m_.charStats.end() ? 0.0f : it->second;
    }
    float getCombatStat(CombatDomain dom, uint8_t ct, uint8_t dt) override {
        if (stats_) ++stats_->statReads;
        return SimItemModel::readCombatEffective(m_.combatStats, static_cast<uint8_t>(dom), ct, dt);
    }
    float getSkillStat(uint8_t st, uint8_t isMod) override {
        if (stats_) ++stats_->statReads;
        auto it = m_.skillStats.find((static_cast<uint32_t>(st) << 8) | isMod);
        return it == m_.skillStats.end() ? 0.0f : it->second;
    }
    float getShieldStat(uint8_t f) override {
        if (stats_) ++stats_->statReads;
        return f < 4 ? m_.shieldStats[f] : 0.0f;
    }
    float getPetCharStat(uint8_t attr, uint8_t mode) override {
        if (stats_) ++stats_->statReads;
        auto it = m_.petCharStats.find((static_cast<uint32_t>(attr) << 8) | mode);
        return it == m_.petCharStats.end() ? 0.0f : it->second;
    }
    float getPetCombatStat(CombatDomain dom, uint8_t ct, uint8_t dt) override {
        if (stats_) ++stats_->statReads;
        return SimItemModel::readCombatEffective(m_.petCombatStats, static_cast<uint8_t>(dom), ct, dt);
    }
    float getConversion(uint8_t scope, uint8_t f, uint8_t t) override {
        if (stats_) ++stats_->statReads;
        auto it = m_.conversions.find((static_cast<uint32_t>(scope) << 16) | (static_cast<uint32_t>(f) << 8) | t);
        return it == m_.conversions.end() ? 0.0f : it->second;
    }
    float getRacialDamage(uint8_t raceId) override {
        if (stats_) ++stats_->statReads;
        if (raceId == 0) {
            float best = 0.0f;
            for (const auto& kv : m_.racialDamage) {
                if (kv.second > best) best = kv.second;
            }
            return best;
        }
        auto it = m_.racialDamage.find(raceId);
        return it == m_.racialDamage.end() ? 0.0f : it->second;
    }
    int32_t getAllSkillAugment() override {
        if (stats_) ++stats_->statReads;
        return m_.allSkillAugment;
    }
    int32_t getSkillAugmentForSet(SkillAugmentMode mode, const CompiledProgram& prog, uint16_t setIdx) override {
        if (stats_) ++stats_->statReads;
        if (mode == SkillAugmentMode::MASTERY_SET) {
            int32_t sum = 0;
            for (const auto& kv : m_.masteryAugments) {
                if (prog.matchRecordSet(setIdx, kv.first, fnv1a64(kv.first))) sum += kv.second;
            }
            return sum;
        }
        if (mode == SkillAugmentMode::SKILL_SET) {
            int32_t sum = 0;
            for (const auto& kv : m_.skillAugments) {
                if (prog.matchRecordSet(setIdx, kv.first, fnv1a64(kv.first))) sum += kv.second;
            }
            return sum;
        }
        if (mode == SkillAugmentMode::HAS_SKILL_MOD_SET) {
            for (const auto& k : m_.skillModifiers) {
                if (prog.matchRecordSet(setIdx, k, fnv1a64(k))) return 1;
            }
            return 0;
        }
        return 0;
    }
    void fillItemView(GdsfItemViewV1& outView) override { m_.fillView(outView); }
    bool tryReadDynamicProp(uint64_t keyHash, GdsfExtValue& outVal) override {
        auto it = m_.dynamicProps.find(keyHash);
        if (it == m_.dynamicProps.end()) return false;
        outVal = {};
        outVal.type = it->second.tag;
        switch (it->second.tag) {
            case GDSF_VAL_BOOL:    outVal.b = it->second.b ? 1 : 0; return true;
            case GDSF_VAL_FLOAT64: outVal.f64 = it->second.num; return true;
            case GDSF_VAL_STRING:  outVal.str = it->second.str.c_str(); return true;
            default: return false;
        }
    }

private:
    const SimItemModel& m_;
    VmExecStats* stats_ = nullptr;
};

// ---- 模拟外部 Provider 回调（标量 + 集合）----

uint8_t simElemHasFlag(uint8_t flagId, void* ud) {
    const auto* m = static_cast<const SimItemModel*>(ud);
    return (m && flagId < 10 && m->flags[flagId]) ? 1 : 0;
}

int32_t simElemReadStat(uint8_t statKind, uint32_t a, uint32_t b, uint32_t c, double* outVal, void* ud) {
    const auto* m = static_cast<const SimItemModel*>(ud);
    if (!m || !outVal) return -1;
    switch (statKind) {
        case GDSF_ELEM_STAT_CHAR: {
            auto it = m->charStats.find((a << 8) | b);
            *outVal = it == m->charStats.end() ? 0.0 : static_cast<double>(it->second);
            return 0;
        }
        case GDSF_ELEM_STAT_COMBAT:
            *outVal = static_cast<double>(SimItemModel::readCombatEffective(m->combatStats, static_cast<uint8_t>(a), static_cast<uint8_t>(b), static_cast<uint8_t>(c)));
            return 0;
        case GDSF_ELEM_STAT_SKILL: {
            auto it = m->skillStats.find((a << 8) | b);
            *outVal = it == m->skillStats.end() ? 0.0 : static_cast<double>(it->second);
            return 0;
        }
        case GDSF_ELEM_STAT_SHIELD:
            *outVal = a < 4 ? static_cast<double>(m->shieldStats[a]) : 0.0;
            return 0;
        case GDSF_ELEM_STAT_PET_CHAR: {
            auto it = m->petCharStats.find((a << 8) | b);
            *outVal = it == m->petCharStats.end() ? 0.0 : static_cast<double>(it->second);
            return 0;
        }
        case GDSF_ELEM_STAT_PET_COMBAT:
            *outVal = static_cast<double>(SimItemModel::readCombatEffective(m->petCombatStats, static_cast<uint8_t>(a), static_cast<uint8_t>(b), static_cast<uint8_t>(c)));
            return 0;
        case GDSF_ELEM_STAT_CONVERSION: {
            auto it = m->conversions.find((a << 16) | (b << 8) | c);
            *outVal = it == m->conversions.end() ? 0.0 : static_cast<double>(it->second);
            return 0;
        }
        case GDSF_ELEM_STAT_ALL_SKILLS:
            *outVal = static_cast<double>(m->allSkillAugment);
            return 0;
        case GDSF_ELEM_STAT_RACIAL_DMG: {
            if (a == 0) {
                float best = 0.0f;
                for (const auto& kv : m->racialDamage) {
                    if (kv.second > best) best = kv.second;
                }
                *outVal = static_cast<double>(best);
                return 0;
            }
            auto it = m->racialDamage.find(a);
            *outVal = it == m->racialDamage.end() ? 0.0 : static_cast<double>(it->second);
            return 0;
        }
        default:
            return -1;
    }
}

int32_t simElemReadPropByHash(uint64_t keyHash, GdsfExtValue* outVal, void* ud) {
    const auto* m = static_cast<const SimItemModel*>(ud);
    if (!m || !outVal) return -1;
    auto it = m->dynamicProps.find(keyHash);
    if (it == m->dynamicProps.end()) return -1;
    *outVal = {};
    outVal->type = it->second.tag;
    switch (it->second.tag) {
        case GDSF_VAL_BOOL:    outVal->b = it->second.b ? 1 : 0; return 0;
        case GDSF_VAL_FLOAT64: outVal->f64 = it->second.num; return 0;
        case GDSF_VAL_STRING:  outVal->str = it->second.str.c_str(); return 0;
        default: return -1;
    }
}

struct MockScalarBinding {
    SimItemModel::DynVal val;
};

int32_t mockScalarInvoke(const GdsfItemViewV1*, const GdsfExtValue*, uint32_t, GdsfExtValue* out, void* ud) {
    const auto* b = static_cast<const MockScalarBinding*>(ud);
    if (!b || !out || b->val.tag == GDSF_VAL_UNKNOWN) return GDSF_EXT_UNAVAILABLE;
    *out = {};
    out->type = b->val.tag;
    switch (b->val.tag) {
        case GDSF_VAL_BOOL:    out->b = b->val.b ? 1 : 0; return GDSF_EXT_OK;
        case GDSF_VAL_FLOAT64: out->f64 = b->val.num; return GDSF_EXT_OK;
        case GDSF_VAL_STRING:  out->str = b->val.str.c_str(); return GDSF_EXT_OK;
        default: return GDSF_EXT_UNAVAILABLE;
    }
}

struct MockCollectionBinding {
    std::vector<SimItemModel> items;
};

int32_t mockCollectionInvoke(const GdsfItemViewV1*, const GdsfExtValue*, uint32_t,
                             GdsfElemVisitorFn visitor, void* vmCtx, void* ud) {
    const auto* col = static_cast<const MockCollectionBinding*>(ud);
    if (!col || !visitor) return GDSF_EXT_UNAVAILABLE;
    for (const auto& it : col->items) {
        GdsfItemViewV1 view{};
        it.fillView(view);
        GdsfExtElemV1 elem{};
        elem.structSize = sizeof(GdsfExtElemV1);
        elem.view = &view;
        elem.hasFlag = &simElemHasFlag;
        elem.readStat = &simElemReadStat;
        elem.readPropByHash = &simElemReadPropByHash;
        elem.elemUserData = const_cast<SimItemModel*>(&it);
        if (visitor(&elem, vmCtx) != 0) break;
    }
    return GDSF_EXT_OK;
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

bool verifySfbinBytes(const uint8_t* data, size_t size, std::string& outError) {
    const auto vr = verifyAndLoadSfbin(data, size, 1);
    if (!vr.ok) {
        outError = vr.error;
        return false;
    }
    return true;
}

std::string simulateSfbinJson(const uint8_t* sfbin, size_t sfbinSize, const char* simItemJson) {
    auto failJson = [](const std::string& err) {
        return std::string("{\"ok\":false,\"error\":\"") + jsonEscapeUtf8(err.c_str()) + "\"}";
    };

    const auto vr = verifyAndLoadSfbin(sfbin, sfbinSize, 1);
    if (!vr.ok || !vr.program) {
        return failJson(vr.error.empty() ? "invalid sfbin" : vr.error);
    }

    JVal root;
    if (simItemJson && simItemJson[0] != '\0') {
        if (!parseMiniJson(simItemJson, root) || root.kind != JVal::Kind::Object) {
            return failJson("invalid simItemJson");
        }
    } else {
        root.kind = JVal::Kind::Object;
    }

    const SimItemModel itemModel = SimItemModel::fromJson(root);

    // 解析模拟外部扩展数据（readyProviders / mockExtValues / mockExtCollections）
    std::set<std::string> readyProviders;
    if (auto* v = root.get("readyProviders"); v && v->kind == JVal::Kind::Array) {
        for (const auto& x : v->arr) readyProviders.insert(toLowerAscii(x.asStr()));
    }
    std::unordered_map<std::string, SimItemModel::DynVal> mockScalars;
    if (auto* v = root.get("mockExtValues"); v && v->kind == JVal::Kind::Object) {
        for (const auto& kv : v->obj) {
            mockScalars[toLowerAscii(kv.first)] = SimItemModel::toDynVal(kv.second);
        }
    }
    std::unordered_map<std::string, std::vector<SimItemModel>> mockCols;
    if (auto* v = root.get("mockExtCollections"); v && v->kind == JVal::Kind::Object) {
        for (const auto& kv : v->obj) {
            if (kv.second.kind != JVal::Kind::Array) continue;
            std::vector<SimItemModel> vec;
            vec.reserve(kv.second.arr.size());
            for (const auto& elemJ : kv.second.arr) {
                vec.push_back(SimItemModel::fromJson(elemJ));
            }
            mockCols[toLowerAscii(kv.first)] = std::move(vec);
        }
    }

    // 构造与真实 C++ VM 完全一致的 ResolvedExtTable（直接按程序的 extImports 精准绑定）
    auto extTable = std::make_shared<ResolvedExtTable>();
    extTable->registryEpoch = 1;
    extTable->slots.resize(vr.program->extImports.size());

    std::vector<std::unique_ptr<MockScalarBinding>> scalarHolders;
    std::vector<std::unique_ptr<MockCollectionBinding>> colHolders;

    for (size_t i = 0; i < vr.program->extImports.size(); ++i) {
        const auto& imp = vr.program->extImports[i];
        auto& slot = extTable->slots[i];
        slot.providerId = imp.providerId;
        slot.fnName = imp.fnName;
        slot.returnType = imp.returnType;
        slot.argc = imp.argc;
        for (uint32_t a = 0; a < imp.argc; ++a) slot.argTypes[a] = imp.argTypes[a];

        const std::string pidLower = toLowerAscii(imp.providerId);
        const std::string fullKey = pidLower + "." + toLowerAscii(imp.fnName);

        if (imp.fnName == "__ready__") {
            slot.providerRegistered = readyProviders.count(pidLower) > 0;
            continue;
        }
        if (imp.returnType == GDSF_VAL_COLLECTION) {
            auto cit = mockCols.find(fullKey);
            if (cit != mockCols.end()) {
                slot.providerRegistered = true;
                auto holder = std::make_unique<MockCollectionBinding>();
                holder->items = cit->second;
                slot.collectionFn = &mockCollectionInvoke;
                slot.userData = holder.get();
                colHolders.push_back(std::move(holder));
            }
            continue;
        }
        auto sit = mockScalars.find(fullKey);
        if (sit != mockScalars.end() && sit->second.tag != GDSF_VAL_UNKNOWN) {
            slot.providerRegistered = true;
            auto holder = std::make_unique<MockScalarBinding>();
            holder->val = sit->second;
            slot.fn = &mockScalarInvoke;
            slot.userData = holder.get();
            // 按实际模拟值类型调整 returnType 以便 VM 正确入栈
            slot.returnType = holder->val.tag;
            scalarHolders.push_back(std::move(holder));
        }
    }

    VmExecStats stats{};
    SimItemDataSource src(itemModel, &stats);
    const FilterDecision dec = executeProgram(*vr.program, extTable.get(), src, &stats);

    std::ostringstream oss;
    oss << "{"
        << "\"ok\":true,"
        << "\"matched\":" << (dec.matched ? "true" : "false") << ","
        << "\"matchedRuleIndex\":" << (dec.matched ? static_cast<int32_t>(dec.matchedRule) : -1) << ","
        << "\"visibility\":" << static_cast<int32_t>(dec.visibility) << ","
        << "\"beam\":" << static_cast<int32_t>(dec.beam) << ","
        << "\"minimap\":" << static_cast<int32_t>(dec.minimap) << ","
        << "\"sound\":" << static_cast<int32_t>(dec.sound) << ","
        << "\"color\":" << static_cast<int32_t>(dec.color) << ","
        << "\"instructionsExecuted\":" << stats.instructionsExecuted << ","
        << "\"statReads\":" << stats.statReads
        << "}";
    return oss.str();
}

}  // namespace vm
}  // namespace gdsf
