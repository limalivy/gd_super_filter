// 离线单元测试：.sfbin 字节码校验器 + 无循环栈式 VM + 开放外部函数注册表 + 缓存失效
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

#include "gdsf_ext_abi.h"
#include "vm/eval_cache.h"
#include "vm/ext_registry.h"
#include "vm/gdsf_compiler.h"
#include "vm/gdsf_syntax.h"
#include "vm/gdsf_typechecker.h"
#include "vm/prop_table.h"
#include "vm/runtime_schema.h"
#include "vm/sfbin_format.h"
#include "vm/sim_bridge.h"
#include "vm/verifier.h"
#include "vm/vm.h"

using namespace gdsf::vm;

namespace {

int g_pass = 0;
int g_fail = 0;

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr);  \
            ++g_fail;                                                               \
            return;                                                                 \
        }                                                                           \
    } while (0)

// 简单 .sfbin 组装器（测试用）
class SfbinBuilder {
public:
    struct PrecSpec {
        std::string basePath;
        uint32_t entryPc = 0;
        uint16_t ruleIdx = 0;
    };

    VisibilityAction fallbackMode = VisibilityAction::VANILLA;
    uint32_t ruleCount = 1;
    uint32_t generalEntryPc = 0;
    uint32_t generalEndPc = 0xFFFFFFFFu;
    std::vector<char> strPool;
    std::vector<std::vector<std::string>> recordSets;
    std::vector<ExtImportData> extImports;
    std::vector<PrecSpec> precisionEntries;
    std::vector<LambdaSliceEntry> lambdas;
    std::vector<uint8_t> code;

    void addPrecisionEntry(const std::string& basePath, uint32_t entryPc, uint16_t ruleIdx) {
        precisionEntries.push_back(PrecSpec{normalizeRecordPath(basePath), entryPc, ruleIdx});
    }
    uint16_t addLambda(uint32_t startPc, uint32_t endPc) {
        const uint16_t id = static_cast<uint16_t>(lambdas.size());
        lambdas.push_back(LambdaSliceEntry{startPc, endPc, 0});
        return id;
    }

    uint32_t addStr(const std::string& s) {
        const uint32_t off = static_cast<uint32_t>(strPool.size());
        strPool.insert(strPool.end(), s.begin(), s.end());
        strPool.push_back('\0');
        return off;
    }

    uint16_t addRecordSet(std::vector<std::string> paths) {
        const uint16_t idx = static_cast<uint16_t>(recordSets.size());
        recordSets.push_back(std::move(paths));
        return idx;
    }

    uint16_t addExtImport(const std::string& prov, const std::string& fn, uint8_t retType,
                          std::initializer_list<uint8_t> argTypes) {
        const uint16_t idx = static_cast<uint16_t>(extImports.size());
        ExtImportData d;
        d.providerId = prov;
        d.fnName = fn;
        d.returnType = retType;
        d.argc = static_cast<uint8_t>(argTypes.size());
        size_t i = 0;
        for (uint8_t t : argTypes) d.argTypes[i++] = t;
        extImports.push_back(std::move(d));
        return idx;
    }

    void emitOp(Opcode op) { code.push_back(static_cast<uint8_t>(op)); }
    void emitU8(uint8_t v) { code.push_back(v); }
    void emitU16(uint16_t v) {
        const size_t pos = code.size();
        code.resize(pos + 2);
        std::memcpy(code.data() + pos, &v, 2);
    }
    void emitI32(int32_t v) {
        const size_t pos = code.size();
        code.resize(pos + 4);
        std::memcpy(code.data() + pos, &v, 4);
    }
    void emitF32(float v) {
        const size_t pos = code.size();
        code.resize(pos + 4);
        std::memcpy(code.data() + pos, &v, 4);
    }
    void emitU32(uint32_t v) {
        const size_t pos = code.size();
        code.resize(pos + 4);
        std::memcpy(code.data() + pos, &v, 4);
    }
    void emitU64(uint64_t v) {
        const size_t pos = code.size();
        code.resize(pos + 8);
        std::memcpy(code.data() + pos, &v, 8);
    }
    void emitF64(double v) {
        const size_t pos = code.size();
        code.resize(pos + 8);
        std::memcpy(code.data() + pos, &v, 8);
    }

    size_t emitJumpPlaceholder(Opcode op) {
        emitOp(op);
        const size_t patchPos = code.size();
        emitU16(0);
        return patchPos;
    }

    void patchJumpHere(size_t patchPos) {
        const uint16_t rel = static_cast<uint16_t>(code.size() - (patchPos + 2));
        std::memcpy(code.data() + patchPos, &rel, 2);
    }

    std::vector<uint8_t> build() {
        std::vector<uint8_t> rsSec;
        if (!recordSets.empty()) {
            auto appendU32 = [&](uint32_t v) {
                const size_t p = rsSec.size();
                rsSec.resize(p + 4);
                std::memcpy(rsSec.data() + p, &v, 4);
            };
            auto appendU64 = [&](uint64_t v) {
                const size_t p = rsSec.size();
                rsSec.resize(p + 8);
                std::memcpy(rsSec.data() + p, &v, 8);
            };
            appendU32(static_cast<uint32_t>(recordSets.size()));
            for (const auto& set : recordSets) {
                std::vector<std::pair<uint64_t, uint32_t>> entries;
                for (const auto& raw : set) {
                    const std::string norm = normalizeRecordPath(raw);
                    entries.push_back({fnv1a64(norm), addStr(norm)});
                }
                std::sort(entries.begin(), entries.end());
                appendU32(static_cast<uint32_t>(entries.size()));
                for (const auto& e : entries) appendU64(e.first);
                for (const auto& e : entries) appendU32(e.second);
            }
        }

        std::vector<uint8_t> extSec;
        if (!extImports.empty()) {
            auto appendU32 = [&](uint32_t v) {
                const size_t p = extSec.size();
                extSec.resize(p + 4);
                std::memcpy(extSec.data() + p, &v, 4);
            };
            appendU32(static_cast<uint32_t>(extImports.size()));
            for (const auto& imp : extImports) {
                appendU32(addStr(imp.providerId));
                appendU32(addStr(imp.fnName));
                extSec.push_back(imp.returnType);
                extSec.push_back(imp.argc);
                for (uint32_t a = 0; a < kMaxExtArgs; ++a) extSec.push_back(imp.argTypes[a]);
            }
        }

        std::vector<uint8_t> precSec;
        if (!precisionEntries.empty()) {
            std::vector<PrecisionTableDiskEntry> disk;
            disk.reserve(precisionEntries.size());
            for (const auto& pe : precisionEntries) {
                PrecisionTableDiskEntry d{};
                d.baseRecordHash = fnv1a64(pe.basePath);
                d.baseStrOff = addStr(pe.basePath);
                d.entryPc = pe.entryPc;
                d.ruleIdx = pe.ruleIdx;
                d.reserved = 0;
                disk.push_back(d);
            }
            std::sort(disk.begin(), disk.end(), [](const auto& a, const auto& b) {
                return a.baseRecordHash < b.baseRecordHash;
            });
            const uint32_t cnt = static_cast<uint32_t>(disk.size());
            precSec.resize(4 + disk.size() * sizeof(PrecisionTableDiskEntry));
            std::memcpy(precSec.data(), &cnt, 4);
            std::memcpy(precSec.data() + 4, disk.data(), disk.size() * sizeof(PrecisionTableDiskEntry));
        }

        std::vector<uint8_t> lamSec;
        if (!lambdas.empty()) {
            const uint32_t cnt = static_cast<uint32_t>(lambdas.size());
            lamSec.resize(4 + lambdas.size() * sizeof(LambdaTableDiskEntry));
            std::memcpy(lamSec.data(), &cnt, 4);
            for (size_t i = 0; i < lambdas.size(); ++i) {
                LambdaTableDiskEntry d{};
                d.startPc = lambdas[i].startPc;
                d.endPc = lambdas[i].endPc;
                d.returnKind = lambdas[i].returnKind;
                std::memcpy(lamSec.data() + 4 + i * sizeof(LambdaTableDiskEntry), &d, sizeof(d));
            }
        }

        SfbinHeader hdr{};
        std::memcpy(hdr.magic, kSfbinMagic, 4);
        hdr.formatVersion = kSfbinFormatVersion;
        hdr.vmSpecVersion = kSfbinVmSpecVersion;
        hdr.fallbackMode = static_cast<uint8_t>(fallbackMode);
        hdr.maxStackDepth = kMaxStackDepth;
        hdr.ruleCount = ruleCount;
        hdr.generalEntryPc = generalEntryPc;
        hdr.generalEndPc = (generalEndPc == 0xFFFFFFFFu) ? static_cast<uint32_t>(code.size()) : generalEndPc;

        uint32_t cursor = sizeof(SfbinHeader);
        hdr.stringPoolOff = cursor;
        hdr.stringPoolSize = static_cast<uint32_t>(strPool.size());
        cursor += hdr.stringPoolSize;

        hdr.recordSetOff = cursor;
        hdr.recordSetSize = static_cast<uint32_t>(rsSec.size());
        cursor += hdr.recordSetSize;

        hdr.extImportOff = cursor;
        hdr.extImportSize = static_cast<uint32_t>(extSec.size());
        cursor += hdr.extImportSize;

        hdr.precisionTableOff = cursor;
        hdr.precisionTableSize = static_cast<uint32_t>(precSec.size());
        cursor += hdr.precisionTableSize;

        hdr.lambdaTableOff = cursor;
        hdr.lambdaTableSize = static_cast<uint32_t>(lamSec.size());
        cursor += hdr.lambdaTableSize;

        hdr.bytecodeOff = cursor;
        hdr.bytecodeSize = static_cast<uint32_t>(code.size());
        cursor += hdr.bytecodeSize;

        std::vector<uint8_t> out(cursor, 0);
        if (!strPool.empty()) std::memcpy(out.data() + hdr.stringPoolOff, strPool.data(), strPool.size());
        if (!rsSec.empty())   std::memcpy(out.data() + hdr.recordSetOff, rsSec.data(), rsSec.size());
        if (!extSec.empty())  std::memcpy(out.data() + hdr.extImportOff, extSec.data(), extSec.size());
        if (!precSec.empty()) std::memcpy(out.data() + hdr.precisionTableOff, precSec.data(), precSec.size());
        if (!lamSec.empty())  std::memcpy(out.data() + hdr.lambdaTableOff, lamSec.data(), lamSec.size());
        if (!code.empty())    std::memcpy(out.data() + hdr.bytecodeOff, code.data(), code.size());

        hdr.crc32 = computeCrc32(out.data() + sizeof(SfbinHeader), out.size() - sizeof(SfbinHeader));
        std::memcpy(out.data(), &hdr, sizeof(SfbinHeader));
        return out;
    }
};

struct MockItem : public IItemDataSource {
    uint32_t objectId = 1001;
    int32_t classification = 2;       // Rare
    int32_t dropClassification = 2;
    int32_t itemType = 1;             // Head
    int32_t weaponType = 0;
    int32_t itemLevel = 94;
    int32_t reqLevel = 94;
    bool hardcore = false;
    bool flags[10] = {};
    std::string records[5];
    std::unordered_map<uint32_t, float> charStats;
    std::unordered_map<uint32_t, float> combatStats;
    std::unordered_map<uint32_t, float> skillStats;
    std::unordered_map<uint32_t, float> petCharStats;
    std::unordered_map<uint32_t, float> petCombatStats;
    std::unordered_map<uint32_t, float> conversions;
    std::unordered_map<uint32_t, float> racialDamage;
    int32_t allSkillAugment = 0;
    std::unordered_map<std::string, int32_t> masteryAugments;
    std::unordered_map<std::string, int32_t> skillAugments;
    std::vector<std::string> skillModifiers;
    float shieldStats[4] = {};

    int statReads = 0;

    int32_t getClassification() override { return classification; }
    int32_t getDropClassification() override { return dropClassification; }
    int32_t getItemType() override { return itemType; }
    int32_t getWeaponType() override { return weaponType; }
    int32_t getItemLevel() override { return itemLevel; }
    int32_t getReqLevel() override { return reqLevel; }
    bool hasFlag(ItemFlag flag) override { return flags[static_cast<size_t>(flag)]; }
    std::string_view getRecordPath(RecordKind kind) override { return records[static_cast<size_t>(kind)]; }

    float getCharStat(uint8_t attrType, uint8_t mode) override {
        ++statReads;
        auto it = charStats.find((static_cast<uint32_t>(attrType) << 8) | mode);
        return (it != charStats.end()) ? it->second : 0.0f;
    }
    float getCombatStat(CombatDomain domain, uint8_t combatType, uint8_t dmgType) override {
        ++statReads;
        const uint32_t k = (static_cast<uint32_t>(domain) << 16) | (static_cast<uint32_t>(combatType) << 8) | dmgType;
        auto it = combatStats.find(k);
        return (it != combatStats.end()) ? it->second : 0.0f;
    }
    float getSkillStat(uint8_t skillType, uint8_t isMod) override {
        ++statReads;
        auto it = skillStats.find((static_cast<uint32_t>(skillType) << 8) | isMod);
        return (it != skillStats.end()) ? it->second : 0.0f;
    }
    float getShieldStat(uint8_t field) override {
        ++statReads;
        return (field < 4) ? shieldStats[field] : 0.0f;
    }
    float getPetCharStat(uint8_t attrType, uint8_t mode) override {
        ++statReads;
        auto it = petCharStats.find((static_cast<uint32_t>(attrType) << 8) | mode);
        return (it != petCharStats.end()) ? it->second : 0.0f;
    }
    float getPetCombatStat(CombatDomain domain, uint8_t combatType, uint8_t dmgType) override {
        ++statReads;
        const uint32_t k = (static_cast<uint32_t>(domain) << 16) | (static_cast<uint32_t>(combatType) << 8) | dmgType;
        auto it = petCombatStats.find(k);
        return (it != petCombatStats.end()) ? it->second : 0.0f;
    }
    float getConversion(uint8_t scope, uint8_t fromType, uint8_t toType) override {
        ++statReads;
        const uint32_t k = (static_cast<uint32_t>(scope) << 16) | (static_cast<uint32_t>(fromType) << 8) | toType;
        auto it = conversions.find(k);
        return (it != conversions.end()) ? it->second : 0.0f;
    }
    float getRacialDamage(uint8_t raceId) override {
        ++statReads;
        if (raceId == 0) {
            float best = 0.0f;
            for (const auto& kv : racialDamage) {
                if (kv.second > best) best = kv.second;
            }
            return best;
        }
        auto it = racialDamage.find(raceId);
        return (it != racialDamage.end()) ? it->second : 0.0f;
    }
    int32_t getAllSkillAugment() override {
        ++statReads;
        return allSkillAugment;
    }
    int32_t getSkillAugmentForSet(SkillAugmentMode mode, const CompiledProgram& prog, uint16_t setIdx) override {
        ++statReads;
        if (mode == SkillAugmentMode::ALL_SKILLS) return allSkillAugment;
        if (mode == SkillAugmentMode::MASTERY_SET) {
            int32_t total = 0;
            for (const auto& [path, lvl] : masteryAugments) {
                const std::string norm = normalizeRecordPath(path);
                if (prog.matchRecordSet(setIdx, norm, fnv1a64(norm))) total += lvl;
            }
            return total;
        }
        if (mode == SkillAugmentMode::SKILL_SET) {
            int32_t total = 0;
            for (const auto& [path, lvl] : skillAugments) {
                const std::string norm = normalizeRecordPath(path);
                if (prog.matchRecordSet(setIdx, norm, fnv1a64(norm))) total += lvl;
            }
            return total;
        }
        if (mode == SkillAugmentMode::HAS_SKILL_MOD_SET) {
            for (const auto& path : skillModifiers) {
                const std::string norm = normalizeRecordPath(path);
                if (prog.matchRecordSet(setIdx, norm, fnv1a64(norm))) return 1;
            }
            return 0;
        }
        return 0;
    }
    void fillItemView(GdsfItemViewV1& v) override {
        v.objectId = objectId;
        v.classification = classification;
        v.dropClassification = dropClassification;
        v.itemLevel = itemLevel;
        v.reqLevel = reqLevel;
        v.itemType = itemType;
        v.weaponType = weaponType;
        v.isHardcore = hardcore ? 1 : 0;
        v.isMI = flags[static_cast<size_t>(ItemFlag::IS_MI)] ? 1 : 0;
        v.isSet = flags[static_cast<size_t>(ItemFlag::IS_SET)] ? 1 : 0;
        v.isAscended = flags[static_cast<size_t>(ItemFlag::IS_ASCENDED)] ? 1 : 0;
        v.baseRecord = records[static_cast<size_t>(RecordKind::BASE)].c_str();
        v.prefixRecord = records[static_cast<size_t>(RecordKind::PREFIX)].c_str();
        v.suffixRecord = records[static_cast<size_t>(RecordKind::SUFFIX)].c_str();
        v.setRecord = records[static_cast<size_t>(RecordKind::SET)].c_str();
        v.modName = "";
    }
};

// 测试 1：基本规则、嵌套短路逻辑、DBR 集合匹配与属性聚合
void testBasicRulesAndShortCircuit() {
    SfbinBuilder b;
    const uint16_t miSet = b.addRecordSet({"Records\\Items\\GearHead\\d015_head.dbr"});

    // Rule 0: base in miSet AND (fireMod > 80.0 AND (fireRes + coldRes + lightRes >= 90.0))
    //         -> show + MI_DOUBLE_RARE beam + LEGENDARY minimap
    b.emitOp(Opcode::MATCH_RECORD_SET); b.emitU8(0); b.emitU16(miSet);
    const size_t sc1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);

    // fireMod (domain=OFFENSE_MOD=2, type=Fire=6, dmgType=Abs=1) > 80.0
    b.emitOp(Opcode::LOAD_COMBAT_STAT); b.emitU8(2); b.emitU8(6); b.emitU8(1);
    b.emitOp(Opcode::PUSH_F32); b.emitF32(80.0f);
    b.emitOp(Opcode::CMP_GT);
    const size_t sc2 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);

    // fireRes(6) + coldRes(5) + lightRes(8) >= 90
    b.emitOp(Opcode::LOAD_COMBAT_STAT); b.emitU8(3); b.emitU8(6); b.emitU8(1);
    b.emitOp(Opcode::LOAD_COMBAT_STAT); b.emitU8(3); b.emitU8(5); b.emitU8(1);
    b.emitOp(Opcode::ADD_F);
    b.emitOp(Opcode::LOAD_COMBAT_STAT); b.emitU8(3); b.emitU8(8); b.emitU8(1);
    b.emitOp(Opcode::ADD_F);
    b.emitOp(Opcode::PUSH_F32); b.emitF32(90.0f);
    b.emitOp(Opcode::CMP_GE);

    b.patchJumpHere(sc2);
    b.patchJumpHere(sc1);

    const size_t skipRule0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::MI_DOUBLE_RARE));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(2); b.emitU8(static_cast<uint8_t>(MinimapStyle::LEGENDARY));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skipRule0);

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);

    // Case A：不匹配基底 → 短路，statReads 必须为 0！
    MockItem itemA;
    itemA.records[0] = "records/items/gearhead/other.dbr";
    const auto decA = executeProgram(*vr.program, nullptr, itemA);
    CHECK(!decA.matched);
    CHECK(decA.visibility == VisibilityAction::VANILLA);
    CHECK(itemA.statReads == 0);

    // Case B：匹配基底 + 火伤 95% + 三抗和 96% → 命中规则 0
    MockItem itemB;
    itemB.records[0] = "records/items/gearhead/d015_head.dbr";
    itemB.combatStats[(2u << 16) | (6u << 8) | 1u] = 95.0f;
    itemB.combatStats[(3u << 16) | (6u << 8) | 1u] = 35.0f;
    itemB.combatStats[(3u << 16) | (5u << 8) | 1u] = 31.0f;
    itemB.combatStats[(3u << 16) | (8u << 8) | 1u] = 30.0f;
    const auto decB = executeProgram(*vr.program, nullptr, itemB);
    CHECK(decB.matched && decB.matchedRule == 0);
    CHECK(decB.visibility == VisibilityAction::SHOW);
    CHECK(decB.beam == BeamStyle::MI_DOUBLE_RARE);
    CHECK(decB.minimap == MinimapStyle::LEGENDARY);

    ++g_pass;
}

// 测试 2：开放外部函数透传（Mock Provider 模拟“某紫装库存 > 5 则隐藏” + 版本失效 + 降级 + 熔断）
struct MockProviderState {
    uint64_t version = 1;
    int32_t  count = 4;
    int32_t  forceStatus = GDSF_EXT_OK;
};

uint64_t mockGetVersion(void* ud) {
    return static_cast<MockProviderState*>(ud)->version;
}

int32_t mockCountCurrent(const GdsfItemViewV1* item, const GdsfExtValue* args, uint32_t argc,
                         GdsfExtValue* out, void* ud) {
    auto* st = static_cast<MockProviderState*>(ud);
    if (st->forceStatus != GDSF_EXT_OK) return st->forceStatus;
    if (!item || argc != 1 || args[0].type != GDSF_VAL_INT32) return GDSF_EXT_ERROR;
    out->type = GDSF_VAL_INT32;
    out->i32 = st->count;
    return GDSF_EXT_OK;
}

void testExternalProviderPassThrough() {
    SfbinBuilder b;
    const uint16_t slot = b.addExtImport("mock_box", "count_current_item", GDSF_VAL_INT32, {GDSF_VAL_INT32});

    // Rule 0: class == Legendary(4) AND mock_box.count_current_item(-1) > 5 -> HIDE + beam NONE
    b.emitOp(Opcode::LOAD_CLASS);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(4);
    b.emitOp(Opcode::CMP_EQ);
    const size_t sc = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);

    b.emitOp(Opcode::PUSH_I32); b.emitI32(-1);
    b.emitOp(Opcode::CALL_EXT); b.emitU16(slot); b.emitU8(1);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(5);
    b.emitOp(Opcode::CMP_GT);
    b.patchJumpHere(sc);

    const size_t skip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::NONE));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skip0);

    // Rule 1: class == Legendary(4) -> SHOW + LEGENDARY beam
    b.emitOp(Opcode::LOAD_CLASS);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(4);
    b.emitOp(Opcode::CMP_EQ);
    const size_t skip1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::LEGENDARY));
    b.emitOp(Opcode::HALT); b.emitU16(1);
    b.patchJumpHere(skip1);

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);

    ExtRegistry reg;
    EvalCache cache;
    MockItem leg;
    leg.objectId = 42;
    leg.classification = 4;
    leg.records[0] = "records/items/gearhead/d999_legendary.dbr";

    // 1) 未注册 Provider：CALL_EXT 返回 Unknown，Unknown > 5 为 false → 安全回落到 Rule 1（显示，不误隐藏！）
    auto tbl0 = reg.resolveFor(*vr.program);
    const auto d0 = executeProgram(*vr.program, tbl0.get(), leg);
    CHECK(d0.matched && d0.matchedRule == 1);
    CHECK(d0.visibility == VisibilityAction::SHOW);

    // 2) 注册 Mock Provider，当前库存 4（<= 5）→ 命中 Rule 1（显示）
    MockProviderState st;
    GdsfExtArgDesc scopeArg{};
    scopeArg.name = "scope";
    scopeArg.type = GDSF_VAL_INT32;
    scopeArg.defaultJson = "0";

    GdsfExtFnDesc fnDesc{};
    fnDesc.name = "count_current_item";
    fnDesc.displayName = "仓库中该装备数量";
    fnDesc.returnType = GDSF_VAL_INT32;
    fnDesc.argc = 1;
    fnDesc.args = &scopeArg;
    fnDesc.fn = &mockCountCurrent;
    fnDesc.userData = &st;

    GdsfProviderDesc prov{};
    prov.structSize = sizeof(GdsfProviderDesc);
    prov.abiVersion = GDSF_EXT_ABI_VERSION;
    prov.providerId = "mock_box";
    prov.displayName = "Mock Box";
    prov.version = "1.0.0";
    prov.getStateVersion = &mockGetVersion;
    prov.functionCount = 1;
    prov.functions = &fnDesc;
    prov.userData = &st;

    CHECK(reg.registerProvider(&prov) == 0);
    auto tbl1 = reg.resolveFor(*vr.program);
    const uint64_t hash1 = reg.computeCombinedStateHash();
    cache.syncVersions(vr.program->versionId, hash1);

    const auto d1 = executeProgram(*vr.program, tbl1.get(), leg);
    cache.store(leg.objectId, d1);
    CHECK(d1.matchedRule == 1 && d1.visibility == VisibilityAction::SHOW);
    FilterDecision cached{};
    CHECK(cache.lookup(leg.objectId, cached) && cached.matchedRule == 1);

    // 3) 玩家捡起 2 件入库 → 库存变 6 且 stateVersion 递增 → 缓存自动失效，地上同类紫装立刻切为 Rule 0（隐藏+关光柱）
    st.count = 6;
    st.version = 2;
    const uint64_t hash2 = reg.computeCombinedStateHash();
    CHECK(hash2 != hash1);
    cache.syncVersions(vr.program->versionId, hash2);
    CHECK(!cache.lookup(leg.objectId, cached));  // 缓存已清空

    const auto d2 = executeProgram(*vr.program, tbl1.get(), leg);
    CHECK(d2.matched && d2.matchedRule == 0);
    CHECK(d2.visibility == VisibilityAction::HIDE);
    CHECK(d2.beam == BeamStyle::NONE);

    // 4) Provider 连续返回错误达到熔断阈值（16 次）→ 自动熔断，保守回落到 Rule 1
    st.forceStatus = GDSF_EXT_ERROR;
    for (uint32_t i = 0; i < kExtMaxConsecutiveErrors; ++i) {
        const auto de = executeProgram(*vr.program, tbl1.get(), leg);
        CHECK(de.matchedRule == 1);
    }
    CHECK(!reg.hasProvider("mock_box"));  // 已熔断

    // 恢复正常后再重新注册可恢复
    st.forceStatus = GDSF_EXT_OK;
    CHECK(reg.registerProvider(&prov) == 0);
    CHECK(reg.hasProvider("mock_box"));

    ++g_pass;
}

// 测试 3：字节码校验器安全拦截反例（损坏 CRC / 非法 Opcode / 0 偏移跳转 / 栈下溢 / 越界索引）
void testVerifierSecurityRejections() {
    // 3.1 篡改 CRC32
    {
        SfbinBuilder b;
        b.emitOp(Opcode::NOP);
        auto bytes = b.build();
        bytes.back() ^= 0xFF;
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.2 非法 Opcode
    {
        SfbinBuilder b;
        b.emitU8(0xEE);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.3 rel == 0 死循环/原地跳转拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::JMP_FWD);
        b.emitU16(0);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.4 跳转到指令中间字节拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::JMP_FWD);
        b.emitU16(1);  // 跳过 PUSH_I32 的 opcode，落到立即数字节内！
        b.emitOp(Opcode::PUSH_I32);
        b.emitI32(123);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.5 栈下溢拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::POP);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.6 栈溢出（>64）拦截
    {
        SfbinBuilder b;
        for (int i = 0; i < 65; ++i) {
            b.emitOp(Opcode::PUSH_BOOL);
            b.emitU8(1);
        }
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.7 越界 RecordSet 索引拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::MATCH_RECORD_SET);
        b.emitU8(0);
        b.emitU16(99);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.8 越界 ExtImport 槽位拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::CALL_EXT);
        b.emitU16(0);
        b.emitU8(0);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.9 LOAD_CONVERSION 非法 scope (>1) 拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::LOAD_CONVERSION);
        b.emitU8(2); b.emitU8(2); b.emitU8(6);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.10 LOAD_SKILL_AUGMENT 非法 mode (>3) 拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::LOAD_SKILL_AUGMENT);
        b.emitU8(4); b.emitU16(0);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }
    // 3.11 LOAD_SKILL_AUGMENT 越界 RecordSet 索引拦截
    {
        SfbinBuilder b;
        b.emitOp(Opcode::LOAD_SKILL_AUGMENT);
        b.emitU8(2); b.emitU16(99);
        auto bytes = b.build();
        CHECK(!verifyAndLoadSfbin(bytes.data(), bytes.size()).ok);
    }

    ++g_pass;
}

// 测试 4：宠物属性、伤害转化、技能/专精加成与技能变异（Option B 新增 4 条 Opcode）
void testPetConversionAndSkillAugments() {
    SfbinBuilder b;
    const uint16_t masterySet = b.addRecordSet({"records/skills/playerclass01/_classtraining_class01.dbr"});
    const uint16_t skillSet   = b.addRecordSet({"records/skills/playerclass01/cadence.dbr"});

    // Rule 0: Pet All Dmg%(domain=2, type=60, dmg=1) >= 80 AND Pet OA%(type=22, mode=0) >= 8
    //         AND Pet Phys->Fire Conv(scope=1, from=2, to=6) >= 50 -> SHOW + DOUBLE_RARE
    b.emitOp(Opcode::LOAD_PET_COMBAT_STAT); b.emitU8(2); b.emitU8(60); b.emitU8(1);
    b.emitOp(Opcode::PUSH_F32); b.emitF32(80.0f);
    b.emitOp(Opcode::CMP_GE);
    const size_t sc0a = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);
    b.emitOp(Opcode::LOAD_PET_CHAR_STAT); b.emitU8(22); b.emitU8(0);
    b.emitOp(Opcode::PUSH_F32); b.emitF32(8.0f);
    b.emitOp(Opcode::CMP_GE);
    const size_t sc0b = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);
    b.emitOp(Opcode::LOAD_CONVERSION); b.emitU8(1); b.emitU8(2); b.emitU8(6);
    b.emitOp(Opcode::PUSH_F32); b.emitF32(50.0f);
    b.emitOp(Opcode::CMP_GE);
    b.patchJumpHere(sc0b);
    b.patchJumpHere(sc0a);
    const size_t skip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::DOUBLE_RARE));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skip0);

    // Rule 1: (+AllSkills >= 1 OR +SoldierMastery >= 1) AND +Cadence >= 2 AND HasSkillMod(Cadence) >= 1
    //         -> SHOW + MI_DOUBLE_RARE
    b.emitOp(Opcode::LOAD_SKILL_AUGMENT); b.emitU8(0); b.emitU16(0);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(1);
    b.emitOp(Opcode::CMP_GE);
    const size_t sc1or = b.emitJumpPlaceholder(Opcode::JMP_IF_TRUE_PEEK);
    b.emitOp(Opcode::POP);
    b.emitOp(Opcode::LOAD_SKILL_AUGMENT); b.emitU8(1); b.emitU16(masterySet);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(1);
    b.emitOp(Opcode::CMP_GE);
    b.patchJumpHere(sc1or);
    const size_t sc1a = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);
    b.emitOp(Opcode::LOAD_SKILL_AUGMENT); b.emitU8(2); b.emitU16(skillSet);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(2);
    b.emitOp(Opcode::CMP_GE);
    const size_t sc1b = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);
    b.emitOp(Opcode::LOAD_SKILL_AUGMENT); b.emitU8(3); b.emitU16(skillSet);
    b.patchJumpHere(sc1b);
    b.patchJumpHere(sc1a);
    const size_t skip1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::MI_DOUBLE_RARE));
    b.emitOp(Opcode::HALT); b.emitU16(1);
    b.patchJumpHere(skip1);

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);

    // Case 1: 宠物装备命中 Rule 0
    MockItem petItem;
    petItem.petCombatStats[(2u << 16) | (60u << 8) | 1u] = 95.0f;
    petItem.petCharStats[(22u << 8) | 0u] = 10.0f;
    petItem.conversions[(1u << 16) | (2u << 8) | 6u] = 50.0f;
    const auto dp = executeProgram(*vr.program, nullptr, petItem);
    CHECK(dp.matched && dp.matchedRule == 0 && dp.beam == BeamStyle::DOUBLE_RARE);

    // Case 2: 技能/专精+变异装备命中 Rule 1
    MockItem skillItem;
    skillItem.masteryAugments["Records\\Skills\\PlayerClass01\\_ClassTraining_Class01.dbr"] = 1;
    skillItem.skillAugments["records/skills/playerclass01/cadence.dbr"] = 3;
    skillItem.skillModifiers.push_back("records/skills/playerclass01/cadence.dbr");
    const auto ds = executeProgram(*vr.program, nullptr, skillItem);
    CHECK(ds.matched && ds.matchedRule == 1 && ds.beam == BeamStyle::MI_DOUBLE_RARE);

    // Case 3: 缺少技能变异 → 不命中
    skillItem.skillModifiers.clear();
    const auto dsMiss = executeProgram(*vr.program, nullptr, skillItem);
    CHECK(!dsMiss.matched);

    ++g_pass;
}

// 测试 5：精准规则 O(1) 哈希直达、无匹配分支回落通用规则、与分段安全隔离
void testPrecisionO1DispatchAndFallthrough() {
    SfbinBuilder b;
    b.ruleCount = 201;

    // 构造 200 条精准规则，只有 #137 需要读取火抗 >= 50；若未命中分支则 END_PRECISION 回落通用规则
    for (uint16_t i = 0; i < 200; ++i) {
        const uint32_t entryPc = static_cast<uint32_t>(b.code.size());
        std::string base = "records/items/gearaccessories/rings/r_" + std::to_string(i) + ".dbr";
        b.addPrecisionEntry(base, entryPc, i);

        if (i == 137) {
            b.emitOp(Opcode::LOAD_COMBAT_STAT); b.emitU8(8); b.emitU8(6); b.emitU8(1);
            b.emitOp(Opcode::PUSH_F32); b.emitF32(50.0f);
            b.emitOp(Opcode::CMP_GE);
            const size_t skip = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
            b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
            b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::ASCENDANT_DOUBLE_RARE));
            b.emitOp(Opcode::HALT); b.emitU16(i);
            b.patchJumpHere(skip);
            b.emitOp(Opcode::END_PRECISION);
        } else {
            b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
            b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::EPIC));
            b.emitOp(Opcode::HALT); b.emitU16(i);
        }
    }

    // 通用规则段：class == 4 -> SHOW + LEGENDARY
    b.generalEntryPc = static_cast<uint32_t>(b.code.size());
    b.emitOp(Opcode::LOAD_CLASS);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(4);
    b.emitOp(Opcode::CMP_EQ);
    const size_t skipGen = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::LEGENDARY));
    b.emitOp(Opcode::HALT); b.emitU16(200);
    b.patchJumpHere(skipGen);

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);
    CHECK(vr.program->precisionEntries.size() == 200);

    // 1) O(1) 直达精准规则 #137 且火抗达标 -> 立即命中且仅 1 次属性读取
    MockItem it137;
    it137.classification = 4;
    it137.records[0] = "records/items/gearaccessories/rings/r_137.dbr";
    it137.combatStats[(8u << 16) | (6u << 8) | 1u] = 65.0f;
    const auto dHit = executeProgram(*vr.program, nullptr, it137);
    CHECK(dHit.matched && dHit.matchedRule == 137 && dHit.beam == BeamStyle::ASCENDANT_DOUBLE_RARE);
    CHECK(it137.statReads == 1);

    // 2) O(1) 直达精准规则 #137 但火抗不足 -> 触发 END_PRECISION 自动回落到通用规则 #200！
    MockItem itFall;
    itFall.classification = 4;
    itFall.records[0] = "records/items/gearaccessories/rings/r_137.dbr";
    itFall.combatStats[(8u << 16) | (6u << 8) | 1u] = 20.0f;
    const auto dFall = executeProgram(*vr.program, nullptr, itFall);
    CHECK(dFall.matched && dFall.matchedRule == 200 && dFall.beam == BeamStyle::LEGENDARY);

    // 3) 不在精准表中的底材 -> O(1) 跳过全部 200 条精准规则，直接进通用规则（0 次属性读取）
    MockItem itOther;
    itOther.classification = 4;
    itOther.records[0] = "records/items/gearhead/not_in_precision.dbr";
    const auto dOther = executeProgram(*vr.program, nullptr, itOther);
    CHECK(dOther.matched && dOther.matchedRule == 200 && itOther.statReads == 0);

    // 4) 安全校验：通用规则段中禁止 END_PRECISION
    SfbinBuilder bad;
    bad.emitOp(Opcode::END_PRECISION);
    const auto badBytes = bad.build();
    CHECK(!verifyAndLoadSfbin(badBytes.data(), badBytes.size(), 1).ok);

    ++g_pass;
}

// 测试 6：虚拟 item Map 静态/动态函数指针表 (LOAD_PROP_HASH)
void testVirtualItemMapPropTable() {
    clearDynamicItemProps();

    // 动态注册一个“未来新版本才有的属性”，无需修改任何 VM Opcode
    registerDynamicItemProp("future.forge_tier", PropBinding{
        [](IItemDataSource& it, uint32_t, uint32_t, uint32_t) -> VmValue {
            return VmValue::makeI32(it.getItemLevel() >= 94 ? 3 : 1);
        },
        0, 0, 0
    });

    SfbinBuilder b;
    // Rule 0: item["res.fire"] >= 40 && item["future.forge_tier"] >= 3 -> SHOW + DOUBLE_RARE
    b.emitOp(Opcode::LOAD_PROP_HASH); b.emitU64(fnv1a64("res.fire"));
    b.emitOp(Opcode::PUSH_F32); b.emitF32(40.0f);
    b.emitOp(Opcode::CMP_GE);
    const size_t sc = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);
    b.emitOp(Opcode::LOAD_PROP_HASH); b.emitU64(fnv1a64("future.forge_tier"));
    b.emitOp(Opcode::PUSH_I32); b.emitI32(3);
    b.emitOp(Opcode::CMP_GE);
    b.patchJumpHere(sc);
    const size_t skip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::DOUBLE_RARE));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skip0);

    // Rule 1: 未注册属性键应返回 Unknown，比较恒为 false（保守降级）
    b.emitOp(Opcode::LOAD_PROP_HASH); b.emitU64(fnv1a64("unknown.nonexistent_prop"));
    b.emitOp(Opcode::PUSH_I32); b.emitI32(0);
    b.emitOp(Opcode::CMP_EQ);
    const size_t skip1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
    b.emitOp(Opcode::HALT); b.emitU16(1);
    b.patchJumpHere(skip1);

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);

    MockItem okItem;
    okItem.itemLevel = 94;
    okItem.combatStats[(8u << 16) | (6u << 8) | 1u] = 45.0f;
    const auto d1 = executeProgram(*vr.program, nullptr, okItem);
    CHECK(d1.matched && d1.matchedRule == 0 && d1.beam == BeamStyle::DOUBLE_RARE);

    MockItem missItem;
    missItem.itemLevel = 50;
    missItem.combatStats[(8u << 16) | (6u << 8) | 1u] = 45.0f;
    const auto d2 = executeProgram(*vr.program, nullptr, missItem);
    CHECK(!d2.matched && d2.visibility == VisibilityAction::VANILLA);

    clearDynamicItemProps();
    ++g_pass;
}

// 测试 7：统一 number(double) 精度、四则运算、一元负号、除零保护与全序自洽容差
void testUnifiedNumberAndArithmetic() {
    SfbinBuilder b;
    // Rule 0: (0.1 + 0.2 == 0.3) && ((10 / 3) * 3 == 10) && ((10 / 3) * 3 >= 10) && !((10 / 3) * 3 < 10)
    //         && (16777216 != 16777217) && (-(3 + 2) == -5) -> SHOW + EPIC
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.1);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.2);
    b.emitOp(Opcode::ADD_F);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.3);
    b.emitOp(Opcode::CMP_EQ);
    const size_t s1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);

    b.emitOp(Opcode::PUSH_NUM); b.emitF64(10.0);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(3.0);
    b.emitOp(Opcode::DIV_F);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(3.0);
    b.emitOp(Opcode::MUL_F);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(10.0);
    b.emitOp(Opcode::CMP_EQ);
    const size_t s2 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);

    b.emitOp(Opcode::PUSH_NUM); b.emitF64(16777216.0);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(16777217.0);
    b.emitOp(Opcode::CMP_NE);
    const size_t s3 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);

    b.emitOp(Opcode::PUSH_NUM); b.emitF64(3.0);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(2.0);
    b.emitOp(Opcode::ADD_F);
    b.emitOp(Opcode::NEG_F);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(-5.0);
    b.emitOp(Opcode::CMP_EQ);

    b.patchJumpHere(s3);
    b.patchJumpHere(s2);
    b.patchJumpHere(s1);
    const size_t skip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::EPIC));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skip0);

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);

    MockItem it;
    const auto d = executeProgram(*vr.program, nullptr, it);
    CHECK(d.matched && d.matchedRule == 0 && d.beam == BeamStyle::EPIC);

    // 除零保守降级：10 / 0 == 0 必须为 false
    SfbinBuilder dz;
    dz.emitOp(Opcode::PUSH_NUM); dz.emitF64(10.0);
    dz.emitOp(Opcode::PUSH_NUM); dz.emitF64(0.0);
    dz.emitOp(Opcode::DIV_F);
    dz.emitOp(Opcode::PUSH_NUM); dz.emitF64(0.0);
    dz.emitOp(Opcode::CMP_EQ);
    const size_t skipDz = dz.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    dz.emitOp(Opcode::SET_ACTION); dz.emitU8(0); dz.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
    dz.emitOp(Opcode::HALT); dz.emitU16(0);
    dz.patchJumpHere(skipDz);
    const auto dzBytes = dz.build();
    const auto vrDz = verifyAndLoadSfbin(dzBytes.data(), dzBytes.size(), 1);
    CHECK(vrDz.ok && vrDz.program != nullptr);
    const auto dDz = executeProgram(*vrDz.program, nullptr, it);
    CHECK(!dDz.matched && dDz.visibility == VisibilityAction::VANILLA);

    ++g_pass;
}

struct MockStashItem {
    double oa = 0.0;
    double da = 0.0;
};

struct MockStashState {
    std::vector<MockStashItem> items;
    int visitedCount = 0;
    uint64_t version = 1;
};

int32_t mockStashElemReadStat(uint8_t statKind, uint32_t a, uint32_t b, uint32_t, double* outVal, void* ud) {
    const auto* si = static_cast<const MockStashItem*>(ud);
    if (!si || !outVal) return GDSF_EXT_ERROR;
    if (statKind == GDSF_ELEM_STAT_CHAR && a == 21 && b == 0) { *outVal = si->oa; return GDSF_EXT_OK; }
    if (statKind == GDSF_ELEM_STAT_CHAR && a == 23 && b == 0) { *outVal = si->da; return GDSF_EXT_OK; }
    *outVal = 0.0;
    return GDSF_EXT_OK;
}

int32_t mockStashIterate(
    const GdsfItemViewV1*, const GdsfExtValue*, uint32_t,
    GdsfElemVisitorFn visitor, void* vmCtx, void* userData) {
    auto* st = static_cast<MockStashState*>(userData);
    if (!st || !visitor) return GDSF_EXT_ERROR;
    for (auto& si : st->items) {
        ++st->visitedCount;
        GdsfItemViewV1 view{};
        view.structSize = sizeof(GdsfItemViewV1);
        GdsfExtElemV1 elem{};
        elem.structSize = sizeof(GdsfExtElemV1);
        elem.view = &view;
        elem.readStat = &mockStashElemReadStat;
        elem.elemUserData = &si;
        if (visitor(&elem, vmCtx) != 0) break;  // 短路终止
    }
    return GDSF_EXT_OK;
}

uint64_t mockStashVersion(void* ud) { return static_cast<const MockStashState*>(ud)->version; }

// 测试 8：受限高阶聚合 (AGG_EXT) + 用户自定义 OA-DA 公式 + 空仓安全 + Verifier 静态安全拦截
void testBoundedAggregateAndCustomFormulas() {
    SfbinBuilder b;
    const uint16_t colSlot = b.addExtImport("stash", "same_base", GDSF_VAL_COLLECTION, {});

    // Rule 0: all_of(ext.stash.same_base(), x => (item.oa - item.da) > (x.oa - x.da)) -> SHOW + ASCENDANT
    b.emitOp(Opcode::AGG_EXT);
    b.emitU16(colSlot); b.emitU8(0); b.emitU8(static_cast<uint8_t>(AggOp::ALL)); b.emitU16(0); b.emitU8(0);
    const size_t skip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::ASCENDANT_DOUBLE_RARE));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skip0);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
    b.emitOp(Opcode::HALT); b.emitU16(1);

    b.generalEndPc = static_cast<uint32_t>(b.code.size());

    // Lambda 0: (item.oa - item.da) > (x.oa - x.da)
    const uint32_t lStart = static_cast<uint32_t>(b.code.size());
    b.emitOp(Opcode::SELECT_CTX); b.emitU8(0);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(21); b.emitU8(0);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(23); b.emitU8(0);
    b.emitOp(Opcode::SUB_F);
    b.emitOp(Opcode::SELECT_CTX); b.emitU8(1);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(21); b.emitU8(0);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(23); b.emitU8(0);
    b.emitOp(Opcode::SUB_F);
    b.emitOp(Opcode::CMP_GT);
    const uint32_t lEnd = static_cast<uint32_t>(b.code.size());
    b.addLambda(lStart, lEnd);

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);

    MockStashState st;
    st.items.push_back({100, 60});
    st.items.push_back({120, 60});
    st.items.push_back({90, 50});  // diffs: 40, 60, 40

    GdsfExtCollectionDesc colDesc{};
    colDesc.name = "same_base";
    colDesc.displayName = "同底材仓库装备";
    colDesc.argc = 0;
    colDesc.iterateFn = &mockStashIterate;
    colDesc.userData = &st;

    GdsfProviderDesc prov{};
    prov.structSize = sizeof(GdsfProviderDesc);
    prov.abiVersion = GDSF_EXT_ABI_VERSION;
    prov.providerId = "stash";
    prov.displayName = "Mock Stash";
    prov.version = "1.0.0";
    prov.getStateVersion = &mockStashVersion;
    prov.collectionCount = 1;
    prov.collections = &colDesc;
    prov.userData = &st;

    ExtRegistry reg;
    CHECK(reg.registerProvider(&prov) == 0);
    auto tbl = reg.resolveFor(*vr.program);

    // 1) 当前装备 OA=130, DA=60 (diff=70 > 60) -> SHOW + ASCENDANT
    MockItem best;
    best.charStats[(21u << 8) | 0u] = 130.0f;
    best.charStats[(23u << 8) | 0u] = 60.0f;
    st.visitedCount = 0;
    const auto dBest = executeProgram(*vr.program, tbl.get(), best);
    CHECK(dBest.matched && dBest.visibility == VisibilityAction::SHOW && dBest.beam == BeamStyle::ASCENDANT_DOUBLE_RARE);
    CHECK(st.visitedCount == 3);

    // 2) 当前装备 OA=110, DA=60 (diff=50 <= 60) -> HIDE，且在第 2 件(diff=60)即短路停止！
    MockItem worse;
    worse.charStats[(21u << 8) | 0u] = 110.0f;
    worse.charStats[(23u << 8) | 0u] = 60.0f;
    st.visitedCount = 0;
    const auto dWorse = executeProgram(*vr.program, tbl.get(), worse);
    CHECK(dWorse.matched && dWorse.visibility == VisibilityAction::HIDE);
    CHECK(st.visitedCount == 2);

    // 3) 空仓库 -> all_of 恒为 true -> 第一件装备必然显示！
    st.items.clear();
    const auto dEmpty = executeProgram(*vr.program, tbl.get(), worse);
    CHECK(dEmpty.matched && dEmpty.visibility == VisibilityAction::SHOW);

    // 4) Verifier 安全门禁：非 Lambda 段禁止 SELECT_CTX(1)
    SfbinBuilder badCtx;
    badCtx.emitOp(Opcode::SELECT_CTX); badCtx.emitU8(1);
    badCtx.emitOp(Opcode::NOP);
    const auto badCtxBytes = badCtx.build();
    CHECK(!verifyAndLoadSfbin(badCtxBytes.data(), badCtxBytes.size(), 1).ok);

    // 5) Verifier 安全门禁：Lambda 出口栈深必须为 1
    SfbinBuilder badLam;
    badLam.emitOp(Opcode::NOP);
    badLam.generalEndPc = static_cast<uint32_t>(badLam.code.size());
    const uint32_t bs = static_cast<uint32_t>(badLam.code.size());
    badLam.emitOp(Opcode::NOP);
    badLam.addLambda(bs, static_cast<uint32_t>(badLam.code.size()));
    const auto badLamBytes = badLam.build();
    CHECK(!verifyAndLoadSfbin(badLamBytes.data(), badLamBytes.size(), 1).ok);

    ++g_pass;
}

// 跨端聚合黄金测试：验证 C# 编译出的 .gdsf (let score + all_of) 字节码在 C++ VM 完整运行
int runGoldenAggTest(const char* path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        std::fprintf(stderr, "[GOLDEN-AGG FAIL] 无法打开文件: %s\n", path);
        return 1;
    }
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    const auto vr = verifyAndLoadSfbin(buf.data(), buf.size(), 1);
    if (!vr.ok || !vr.program) {
        std::fprintf(stderr, "[GOLDEN-AGG FAIL] 校验失败: %s\n", vr.error.c_str());
        return 1;
    }

    MockStashState st;
    st.items.push_back({100, 60});
    st.items.push_back({110, 50});  // OA-DA: 40, 60
    GdsfExtCollectionDesc colDesc{};
    colDesc.name = "same_base";
    colDesc.argc = 0;
    colDesc.iterateFn = &mockStashIterate;
    colDesc.userData = &st;

    GdsfProviderDesc prov{};
    prov.structSize = sizeof(GdsfProviderDesc);
    prov.abiVersion = GDSF_EXT_ABI_VERSION;
    prov.providerId = "mockbox";
    prov.getStateVersion = &mockStashVersion;
    prov.collectionCount = 1;
    prov.collections = &colDesc;
    prov.userData = &st;

    ExtRegistry reg;
    reg.registerProvider(&prov);
    auto tbl = reg.resolveFor(*vr.program);

    MockItem it;
    it.records[0] = "records/items/gearaccessories/rings/d111_ring.dbr";
    it.charStats[(21u << 8) | 0u] = 130.0f;
    it.charStats[(23u << 8) | 0u] = 60.0f;  // diff=70 > 60 -> SHOW
    const auto d1 = executeProgram(*vr.program, tbl.get(), it);
    if (!d1.matched || d1.visibility != VisibilityAction::SHOW || d1.beam != BeamStyle::ASCENDANT_DOUBLE_RARE) {
        std::fprintf(stderr, "[GOLDEN-AGG FAIL] 期望 OA-DA=70 显示，实际 vis=%d beam=%d\n", (int)d1.visibility, (int)d1.beam);
        return 1;
    }

    it.charStats[(21u << 8) | 0u] = 100.0f;  // diff=40 <= 60 -> HIDE
    const auto d2 = executeProgram(*vr.program, tbl.get(), it);
    if (!d2.matched || d2.visibility != VisibilityAction::HIDE) {
        std::fprintf(stderr, "[GOLDEN-AGG FAIL] 期望 OA-DA=40 隐藏，实际 vis=%d\n", (int)d2.visibility);
        return 1;
    }

    std::printf("[GOLDEN-AGG PASS] C# 编译的 .gdsf (let + AGG_EXT) 通过 C++ Verifier + VM v3 实测 (%zu bytes)\n", buf.size());
    return 0;
}

// 跨端黄金测试入口：验证外部 C# 编译器产出的真实 .sfbin 文件
int runGoldenSfbinTest(const char* path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        std::fprintf(stderr, "[GOLDEN FAIL] 无法打开文件: %s\n", path);
        return 1;
    }
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    const auto vr = verifyAndLoadSfbin(buf.data(), buf.size(), 1);
    if (!vr.ok || !vr.program) {
        std::fprintf(stderr, "[GOLDEN FAIL] 校验失败: %s\n", vr.error.c_str());
        return 1;
    }

    // 注册模拟 Provider "gdib" 测试 C# 编译出的 CALL_EXT 规则
    MockProviderState st;
    st.count = 6;
    GdsfExtArgDesc scopeArg{};
    scopeArg.name = "scope";
    scopeArg.type = GDSF_VAL_INT32;
    GdsfExtFnDesc fnDesc{};
    fnDesc.name = "count_current_item";
    fnDesc.returnType = GDSF_VAL_INT32;
    fnDesc.argc = 1;
    fnDesc.args = &scopeArg;
    fnDesc.fn = &mockCountCurrent;
    fnDesc.userData = &st;
    GdsfProviderDesc prov{};
    prov.structSize = sizeof(GdsfProviderDesc);
    prov.abiVersion = GDSF_EXT_ABI_VERSION;
    prov.providerId = "gdib";
    prov.getStateVersion = &mockGetVersion;
    prov.functionCount = 1;
    prov.functions = &fnDesc;
    prov.userData = &st;

    ExtRegistry reg;
    reg.registerProvider(&prov);
    auto tbl = reg.resolveFor(*vr.program);

    // 1) 紫装且 GDIB 数量=6 (>5) → 隐藏
    MockItem leg6;
    leg6.classification = 4;
    leg6.records[0] = "records/items/gearhead/d015_head.dbr";
    const auto d6 = executeProgram(*vr.program, tbl.get(), leg6);
    if (!d6.matched || d6.visibility != VisibilityAction::HIDE) {
        std::fprintf(stderr, "[GOLDEN FAIL] 期望 count=6 紫装隐藏，实际 matched=%d vis=%d rule=%u\n",
                     d6.matched ? 1 : 0, (int)d6.visibility, d6.matchedRule);
        return 1;
    }

    // 2) 紫装且 GDIB 数量=3 (<=5) → 显示 + 紫色光柱
    st.count = 3;
    const auto d3 = executeProgram(*vr.program, tbl.get(), leg6);
    if (!d3.matched || d3.visibility != VisibilityAction::SHOW || d3.beam != BeamStyle::LEGENDARY) {
        std::fprintf(stderr, "[GOLDEN FAIL] 期望 count=3 紫装显示+紫光柱，实际 vis=%d beam=%d\n",
                     (int)d3.visibility, (int)d3.beam);
        return 1;
    }

    // 3) 特绿指定基底且火伤 90% (>80%) → 显示 + 特绿双绿光柱 + 紫星小地图
    MockItem mi;
    mi.classification = 2;
    mi.flags[static_cast<size_t>(ItemFlag::IS_MI)] = true;
    mi.records[0] = "records/items/gearweapons/melee1h/b012_blunt.dbr";
    mi.combatStats[(2u << 16) | (6u << 8) | 1u] = 90.0f;
    const auto dmi = executeProgram(*vr.program, tbl.get(), mi);
    if (!dmi.matched || dmi.visibility != VisibilityAction::SHOW ||
        dmi.beam != BeamStyle::MI_DOUBLE_RARE || dmi.minimap != MinimapStyle::MI_DOUBLE_RARE) {
        std::fprintf(stderr, "[GOLDEN FAIL] 期望特绿高火伤命中，实际 matched=%d vis=%d beam=%d map=%d\n",
                     dmi.matched ? 1 : 0, (int)dmi.visibility, (int)dmi.beam, (int)dmi.minimap);
        return 1;
    }

    std::printf("[GOLDEN PASS] C# 编译产出 .sfbin 通过 C++ Verifier + VM + CALL_EXT 全链路验证 (%zu bytes, %u rules)\n",
                buf.size(), vr.program->ruleCount);
    return 0;
}

// 测试 9：dsl-vm-review 全部回归用例（ext_ready / Kleene 三值 Unknown / 1e-12 整数分辨 / 4096 截断 / ABI 窄化越界）
struct ReviewExtState {
    int callCount = 0;
    int32_t lastI32 = 0;
    float lastF32 = 0.0f;
    int32_t forceStatus = GDSF_EXT_OK;
    int collectionSize = 0;
    int failAtIndex = -1;
};

int32_t reviewCheckI32(const GdsfItemViewV1*, const GdsfExtValue* args, uint32_t argc,
                       GdsfExtValue* out, void* ud) {
    auto* st = static_cast<ReviewExtState*>(ud);
    if (st->forceStatus != GDSF_EXT_OK) return st->forceStatus;
    ++st->callCount;
    if (argc != 1 || args[0].type != GDSF_VAL_INT32) return GDSF_EXT_ERROR;
    st->lastI32 = args[0].i32;
    out->type = GDSF_VAL_INT32;
    out->i32 = st->lastI32;
    return GDSF_EXT_OK;
}

int32_t reviewCheckF32(const GdsfItemViewV1*, const GdsfExtValue* args, uint32_t argc,
                       GdsfExtValue* out, void* ud) {
    auto* st = static_cast<ReviewExtState*>(ud);
    ++st->callCount;
    if (argc != 1 || args[0].type != GDSF_VAL_FLOAT32) return GDSF_EXT_ERROR;
    st->lastF32 = args[0].f32;
    out->type = GDSF_VAL_FLOAT32;
    out->f32 = st->lastF32;
    return GDSF_EXT_OK;
}

int32_t reviewReadStat(uint8_t kind, uint32_t a, uint32_t, uint32_t, double* outVal, void* ud) {
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(ud));
    if (kind == GDSF_ELEM_STAT_CHAR && a == 21) {
        *outVal = static_cast<double>(idx);
        return GDSF_EXT_OK;
    }
    *outVal = 0.0;
    return GDSF_EXT_OK;
}

int32_t reviewIterateMany(const GdsfItemViewV1*, const GdsfExtValue*, uint32_t,
                          GdsfElemVisitorFn visitor, void* vmCtx, void* ud) {
    auto* st = static_cast<ReviewExtState*>(ud);
    for (int i = 0; i < st->collectionSize; ++i) {
        GdsfItemViewV1 iv{};
        iv.structSize = sizeof(GdsfItemViewV1);
        GdsfExtElemV1 elem{};
        elem.structSize = sizeof(GdsfExtElemV1);
        elem.view = &iv;
        elem.readStat = &reviewReadStat;
        const int val = (st->failAtIndex >= 0 && i == st->failAtIndex) ? 0 : (i + 10);
        elem.elemUserData = reinterpret_cast<void*>(static_cast<intptr_t>(val));
        if (visitor(&elem, vmCtx) != 0) break;
    }
    return GDSF_EXT_OK;
}

void testReviewRegressionSuite() {
    // 9.1 P1-4: ext_ready("__ready__") 绑定真实 Provider 注册与熔断状态
    {
        SfbinBuilder b;
        const uint16_t readySlot = b.addExtImport("demo_prov", "__ready__", GDSF_VAL_BOOL, {});
        const uint16_t fnSlot = b.addExtImport("demo_prov", "echo_i32", GDSF_VAL_INT32, {GDSF_VAL_INT32});

        // Rule 0: if ext_ready("demo_prov") { show() } else { hide() }
        b.emitOp(Opcode::EXT_IS_READY); b.emitU16(readySlot);
        const size_t jElse = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
        b.emitOp(Opcode::HALT); b.emitU16(0);
        b.patchJumpHere(jElse);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
        b.emitOp(Opcode::HALT); b.emitU16(1);
        (void)fnSlot;

        const auto bytes = b.build();
        const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
        CHECK(vr.ok && vr.program != nullptr);

        ExtRegistry reg;
        MockItem it;
        // 未注册 -> false -> HIDE
        auto tbl0 = reg.resolveFor(*vr.program);
        CHECK(executeProgram(*vr.program, tbl0.get(), it).visibility == VisibilityAction::HIDE);

        // 注册仅导出 echo_i32（无 "__ready__"）的 Provider -> ext_ready 必须为 true -> SHOW!
        ReviewExtState st;
        GdsfExtArgDesc a0{};
        a0.name = "x";
        a0.type = GDSF_VAL_INT32;
        GdsfExtFnDesc fd{};
        fd.name = "echo_i32";
        fd.returnType = GDSF_VAL_INT32;
        fd.argc = 1;
        fd.args = &a0;
        fd.fn = &reviewCheckI32;
        fd.userData = &st;

        GdsfProviderDesc prov{};
        prov.structSize = sizeof(GdsfProviderDesc);
        prov.abiVersion = GDSF_EXT_ABI_VERSION;
        prov.providerId = "demo_prov";
        prov.functionCount = 1;
        prov.functions = &fd;
        prov.userData = &st;
        CHECK(reg.registerProvider(&prov) == 0);

        auto tbl1 = reg.resolveFor(*vr.program);
        CHECK(executeProgram(*vr.program, tbl1.get(), it).visibility == VisibilityAction::SHOW);

        // 触发熔断后 ext_ready 立即翻回 false -> HIDE!
        tbl1->slots[readySlot].tripped->store(true, std::memory_order_release);
        CHECK(executeProgram(*vr.program, tbl1.get(), it).visibility == VisibilityAction::HIDE);
    }

    // 9.2 P1-5: Kleene 三值逻辑 !(1/0 > 0) 与 !((1/0 > 0) || false) 绝不进入 hide()，且 1e-12 容差可区分 1e9 vs 1e9+1
    {
        SfbinBuilder b;
        // Rule 0: if !((1 / 0 > 0) || false) { hide() }
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(1.0);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.0);
        b.emitOp(Opcode::DIV_F);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.0);
        b.emitOp(Opcode::CMP_GT);
        const size_t jOr = b.emitJumpPlaceholder(Opcode::JMP_IF_TRUE_PEEK);
        b.emitOp(Opcode::PUSH_BOOL); b.emitU8(0);
        b.emitOp(Opcode::OR_MERGE);
        b.patchJumpHere(jOr);
        b.emitOp(Opcode::NOT);
        const size_t jSkip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
        b.emitOp(Opcode::HALT); b.emitU16(0);
        b.patchJumpHere(jSkip0);

        // Rule 1: if 1000000000 == 1000000001 { hide() } (1e-12 容差下必须为 false!)
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(1000000000.0);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(1000000001.0);
        b.emitOp(Opcode::CMP_EQ);
        const size_t jSkip1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
        b.emitOp(Opcode::HALT); b.emitU16(1);
        b.patchJumpHere(jSkip1);

        // Rule 2: if ((1 / 0 > 0) || true) && (0.1 + 0.2 == 0.3) { show() }
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(1.0);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.0);
        b.emitOp(Opcode::DIV_F);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.0);
        b.emitOp(Opcode::CMP_GT);
        const size_t jOr2 = b.emitJumpPlaceholder(Opcode::JMP_IF_TRUE_PEEK);
        b.emitOp(Opcode::PUSH_BOOL); b.emitU8(1);
        b.emitOp(Opcode::OR_MERGE);
        b.patchJumpHere(jOr2);
        const size_t jAnd = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
        b.emitOp(Opcode::POP);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.1);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.2);
        b.emitOp(Opcode::ADD_F);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.3);
        b.emitOp(Opcode::CMP_EQ);
        b.patchJumpHere(jAnd);
        const size_t jSkip2 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
        b.emitOp(Opcode::HALT); b.emitU16(2);
        b.patchJumpHere(jSkip2);

        const auto bytes = b.build();
        const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
        CHECK(vr.ok && vr.program != nullptr);

        MockItem it;
        const auto dec = executeProgram(*vr.program, nullptr, it);
        CHECK(dec.matched && dec.matchedRule == 2 && dec.visibility == VisibilityAction::SHOW);
    }

    // 9.3 P2-2: 聚合达到 4096 上限时，exact 4096 正常返回，4097 截断返回 Unknown，提前短路仍返回精确值
    {
        SfbinBuilder b;
        const uint16_t colSlot = b.addExtImport("many", "items", GDSF_VAL_COLLECTION, {});

        // Rule 0: if all_of(ext.many.items(), x => x.oa > 0) { show() }
        b.emitOp(Opcode::AGG_EXT);
        b.emitU16(colSlot); b.emitU8(0); b.emitU8(static_cast<uint8_t>(AggOp::ALL));
        b.emitU16(0); b.emitU8(0);
        const size_t jSkip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
        b.emitOp(Opcode::HALT); b.emitU16(0);
        b.patchJumpHere(jSkip0);

        // Rule 1: if !all_of(ext.many.items(), x => x.oa > 0) { hide() }
        b.emitOp(Opcode::AGG_EXT);
        b.emitU16(colSlot); b.emitU8(0); b.emitU8(static_cast<uint8_t>(AggOp::ALL));
        b.emitU16(0); b.emitU8(0);
        b.emitOp(Opcode::NOT);
        const size_t jSkip1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
        b.emitOp(Opcode::HALT); b.emitU16(1);
        b.patchJumpHere(jSkip1);

        b.generalEndPc = static_cast<uint32_t>(b.code.size());

        // Lambda 0: x.oa > 0
        const uint32_t lStart = static_cast<uint32_t>(b.code.size());
        b.emitOp(Opcode::SELECT_CTX); b.emitU8(1);
        b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(21); b.emitU8(0);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.0);
        b.emitOp(Opcode::CMP_GT);
        const uint32_t lEnd = static_cast<uint32_t>(b.code.size());
        b.addLambda(lStart, lEnd);

        const auto bytes = b.build();
        const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
        CHECK(vr.ok && vr.program != nullptr);

        ReviewExtState st;
        GdsfExtCollectionDesc cd{};
        cd.name = "items";
        cd.argc = 0;
        cd.iterateFn = &reviewIterateMany;
        cd.userData = &st;
        GdsfProviderDesc prov{};
        prov.structSize = sizeof(GdsfProviderDesc);
        prov.abiVersion = GDSF_EXT_ABI_VERSION;
        prov.providerId = "many";
        prov.collectionCount = 1;
        prov.collections = &cd;
        prov.userData = &st;

        ExtRegistry reg;
        CHECK(reg.registerProvider(&prov) == 0);
        auto tbl = reg.resolveFor(*vr.program);
        MockItem it;

        // 恰好 4096 项全满足 -> true -> Rule 0 (SHOW)
        st.collectionSize = 4096;
        st.failAtIndex = -1;
        auto dExact = executeProgram(*vr.program, tbl.get(), it);
        CHECK(dExact.matched && dExact.matchedRule == 0 && dExact.visibility == VisibilityAction::SHOW);

        // 4097 项未短路 -> 截断返回 Unknown -> Rule 0 不进，Rule 1 (!Unknown == Unknown) 也不进 -> VANILLA (unmatched)!
        st.collectionSize = 4097;
        st.failAtIndex = -1;
        auto dTrunc = executeProgram(*vr.program, tbl.get(), it);
        CHECK(!dTrunc.matched && dTrunc.visibility == VisibilityAction::VANILLA);

        // 5000 项但第 2 项即为 false -> 提前短路返回精确 false -> Rule 1 (!false == true) -> HIDE!
        st.collectionSize = 5000;
        st.failAtIndex = 2;
        auto dShort = executeProgram(*vr.program, tbl.get(), it);
        CHECK(dShort.matched && dShort.matchedRule == 1 && dShort.visibility == VisibilityAction::HIDE);
    }

    // 9.4 P2-5: CALL_EXT double -> int32 / float32 窄化越界拦截（跳过插件调用并返回 Unknown）
    {
        SfbinBuilder b;
        const uint16_t i32Slot = b.addExtImport("narrow", "check_i32", GDSF_VAL_INT32, {GDSF_VAL_INT32});
        const uint16_t f32Slot = b.addExtImport("narrow", "check_f32", GDSF_VAL_FLOAT32, {GDSF_VAL_FLOAT32});

        // Rule 0: check_i32(1e20) == 0 -> 越界不得调用插件，返回 Unknown -> 跳过
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(1e20);
        b.emitOp(Opcode::CALL_EXT); b.emitU16(i32Slot); b.emitU8(1);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.0);
        b.emitOp(Opcode::CMP_EQ);
        const size_t jSkip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
        b.emitOp(Opcode::HALT); b.emitU16(0);
        b.patchJumpHere(jSkip0);

        // Rule 1: check_f32(1e300) > 0 -> 越界不得调用插件，返回 Unknown -> 跳过
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(1e300);
        b.emitOp(Opcode::CALL_EXT); b.emitU16(f32Slot); b.emitU8(1);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(0.0);
        b.emitOp(Opcode::CMP_GT);
        const size_t jSkip1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::HIDE));
        b.emitOp(Opcode::HALT); b.emitU16(1);
        b.patchJumpHere(jSkip1);

        // Rule 2: check_i32(42.4) == 42 -> 合法范围内调用插件并返回 SHOW
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(42.4);
        b.emitOp(Opcode::CALL_EXT); b.emitU16(i32Slot); b.emitU8(1);
        b.emitOp(Opcode::PUSH_NUM); b.emitF64(42.0);
        b.emitOp(Opcode::CMP_EQ);
        const size_t jSkip2 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
        b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
        b.emitOp(Opcode::HALT); b.emitU16(2);
        b.patchJumpHere(jSkip2);

        const auto bytes = b.build();
        const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
        CHECK(vr.ok && vr.program != nullptr);

        ReviewExtState st;
        GdsfExtArgDesc argI32{}; argI32.name = "v"; argI32.type = GDSF_VAL_INT32;
        GdsfExtArgDesc argF32{}; argF32.name = "v"; argF32.type = GDSF_VAL_FLOAT32;

        GdsfExtFnDesc fns[2]{};
        fns[0].name = "check_i32";
        fns[0].returnType = GDSF_VAL_INT32;
        fns[0].argc = 1;
        fns[0].args = &argI32;
        fns[0].fn = &reviewCheckI32;
        fns[0].userData = &st;

        fns[1].name = "check_f32";
        fns[1].returnType = GDSF_VAL_FLOAT32;
        fns[1].argc = 1;
        fns[1].args = &argF32;
        fns[1].fn = &reviewCheckF32;
        fns[1].userData = &st;

        GdsfProviderDesc prov{};
        prov.structSize = sizeof(GdsfProviderDesc);
        prov.abiVersion = GDSF_EXT_ABI_VERSION;
        prov.providerId = "narrow";
        prov.functionCount = 2;
        prov.functions = fns;
        prov.userData = &st;

        ExtRegistry reg;
        CHECK(reg.registerProvider(&prov) == 0);
        auto tbl = reg.resolveFor(*vr.program);
        MockItem it;

        const auto dec = executeProgram(*vr.program, tbl.get(), it);
        CHECK(dec.matched && dec.matchedRule == 2 && dec.visibility == VisibilityAction::SHOW);
        CHECK(st.callCount == 1);  // 前两次越界根本没有调用插件回调！
        CHECK(st.lastI32 == 42);
    }

    ++g_pass;
}

// 测试 10：权威 Schema 单一数据源门禁（零哈希冲突 + Game.dll v1.3.1.2 实证 ID 校验 + sim_bridge 端到端）
void testRuntimeSchemaAndSimBridge() {
    const auto& props = getBuiltinPropDescriptors();
    CHECK(props.size() >= 300);

    std::unordered_map<uint64_t, std::string> hashSeen;
    std::unordered_map<std::string, PropDescriptor> byKey;
    for (const auto& p : props) {
        CHECK(!p.key.empty());
        CHECK(!p.labelZh.empty());
        CHECK(!p.labelEn.empty());
        const uint64_t h = fnv1a64(p.key);
        CHECK(hashSeen.find(h) == hashSeen.end());  // 严禁任何键哈希碰撞或重复键
        hashSeen[h] = p.key;
        byKey[p.key] = p;
    }

    // 强门禁：反汇编实证 Game.dll v1.3.1.2 关键属性 ID（防止旧猜测 ID 回归漂移！）
    auto checkBinding = [&](const char* k, PropBindingKind bk, uint32_t a, uint32_t b, uint32_t c) {
        auto it = byKey.find(k);
        CHECK(it != byKey.end());
        if (it == byKey.end()) return;
        CHECK(it->second.binding == bk);
        CHECK(it->second.a == a && it->second.b == b && it->second.c == c);
    };
    checkBinding("res.pierce",   PropBindingKind::COMBAT_STAT, 8,  4, 1);
    checkBinding("res.poison",   PropBindingKind::COMBAT_STAT, 8,  7, 1);
    checkBinding("res.vit",      PropBindingKind::COMBAT_STAT, 8,  9, 1);
    checkBinding("res.chaos",    PropBindingKind::COMBAT_STAT, 8, 10, 1);
    checkBinding("res.aether",   PropBindingKind::COMBAT_STAT, 8, 11, 1);
    checkBinding("res.bleed",    PropBindingKind::COMBAT_STAT, 8, 15, 1);
    checkBinding("res.stun",     PropBindingKind::COMBAT_STAT, 8, 42, 1);
    checkBinding("res.freeze",   PropBindingKind::COMBAT_STAT, 8, 45, 1);
    checkBinding("res.slow",     PropBindingKind::COMBAT_STAT, 8, 16, 1);
    checkBinding("res.trap",     PropBindingKind::COMBAT_STAT, 8, 44, 1);
    checkBinding("res.petrify",  PropBindingKind::COMBAT_STAT, 8, 46, 1);
    checkBinding("res.disrupt",  PropBindingKind::COMBAT_STAT, 8, 13, 1);
    checkBinding("dmg.all",      PropBindingKind::COMBAT_STAT, 2, 60, 1);
    checkBinding("dmg.crit",     PropBindingKind::COMBAT_STAT, 2, 59, 1);
    checkBinding("dmg.retal_all",PropBindingKind::COMBAT_STAT, 6, 60, 1);
    checkBinding("armor",        PropBindingKind::COMBAT_STAT, 3, 38, 1);
    checkBinding("armor_pct",    PropBindingKind::COMBAT_STAT, 4, 40, 1);
    checkBinding("armor_absorb", PropBindingKind::COMBAT_STAT, 4, 39, 1);
    checkBinding("dmg.burn",     PropBindingKind::COMBAT_STAT, 9,  6, 2);
    checkBinding("dmg_dur.burn", PropBindingKind::COMBAT_STAT,11,  6, 2);
    checkBinding("res_dur.poison",PropBindingKind::COMBAT_STAT,12, 7, 2);
    checkBinding("dmg.da_shred", PropBindingKind::COMBAT_STAT, 0, 23, 2);
    checkBinding("dmg.armor_shred",PropBindingKind::COMBAT_STAT,0,25, 2);
    checkBinding("racial_dmg.chthonic", PropBindingKind::RACIAL_DMG, 4, 0, 0);
    checkBinding("racial_dmg.any",      PropBindingKind::RACIAL_DMG, 0, 0, 0);
    checkBinding("req_red_melee_dex",   PropBindingKind::CHAR_STAT, 33, 0, 0);
    checkBinding("req_red_armor_str",   PropBindingKind::CHAR_STAT, 47, 0, 0);
    checkBinding("run_spd_max",         PropBindingKind::CHAR_STAT, 18, 1, 0);
    checkBinding("pet.res.convert",     PropBindingKind::PET_COMBAT, 8, 51, 1);
    checkBinding("life_regen",   PropBindingKind::CHAR_STAT,   6,  0, 0);
    checkBinding("energy_regen", PropBindingKind::CHAR_STAT,   7,  0, 0);
    checkBinding("constitution", PropBindingKind::CHAR_STAT,  10,  0, 0);
    checkBinding("heal_inc",     PropBindingKind::CHAR_STAT,  11,  1, 0);
    checkBinding("dodge",        PropBindingKind::CHAR_STAT,  27,  0, 0);
    checkBinding("deflect",      PropBindingKind::CHAR_STAT,  28,  0, 0);
    checkBinding("pet.dmg_all",  PropBindingKind::PET_COMBAT,  2, 60, 1);
    checkBinding("pet.crit",     PropBindingKind::PET_COMBAT,  2, 59, 1);
    checkBinding("conv.phys_to_aether", PropBindingKind::CONVERSION, 0, 2, 11);

    // 验证通过 LOAD_PROP_HASH 查询修正后的 res.pierce(combatType=4) 真实生效
    MockItem mi;
    mi.combatStats[(8u << 16) | (4u << 8) | 1u] = 38.0f;
    const VmValue pierceVal = lookupVirtualItemProp(fnv1a64("res.pierce"), mi);
    CHECK(pierceVal.tag == GDSF_VAL_FLOAT64 && pierceVal.num == 38.0);

    // 验证 Schema JSON 包含核心元数据，且品质枚举严格排除非装备（Quest/Blueprint/Potion/Component）
    const std::string& schemaJson = getRuntimeSchemaJson();
    CHECK(schemaJson.find("\"version\": \"1.3.1.2\"") != std::string::npos);
    CHECK(schemaJson.find("\"Game.dll\"") != std::string::npos);
    CHECK(schemaJson.find("\"res.pierce\"") != std::string::npos);
    CHECK(schemaJson.find("\"racial_dmg.chthonic\"") != std::string::npos);
    CHECK(schemaJson.find("\"racial_type\"") != std::string::npos);
    CHECK(schemaJson.find("\"Scroll/Blueprint\"") == std::string::npos);
    CHECK(schemaJson.find("\"Quest\"") == std::string::npos);
    CHECK(schemaJson.find("\"Potion\"") == std::string::npos);

    // 验证 sim_bridge 端到端真实执行（含集合聚合与统计计数）
    SfbinBuilder b;
    const uint16_t colSlot = b.addExtImport("stash", "same_base", GDSF_VAL_COLLECTION, {});
    b.emitOp(Opcode::AGG_EXT);
    b.emitU16(colSlot); b.emitU8(0); b.emitU8(static_cast<uint8_t>(AggOp::ALL)); b.emitU16(0); b.emitU8(0);
    const size_t skip = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::LEGENDARY));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skip);
    b.generalEndPc = static_cast<uint32_t>(b.code.size());
    const uint32_t ls = static_cast<uint32_t>(b.code.size());
    b.emitOp(Opcode::SELECT_CTX); b.emitU8(0);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(21); b.emitU8(0);
    b.emitOp(Opcode::SELECT_CTX); b.emitU8(1);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(21); b.emitU8(0);
    b.emitOp(Opcode::CMP_GT);
    b.addLambda(ls, static_cast<uint32_t>(b.code.size()));

    const auto bytes = b.build();
    std::string verr;
    CHECK(verifySfbinBytes(bytes.data(), bytes.size(), verr));
    const std::string simOut = simulateSfbinJson(
        bytes.data(), bytes.size(),
        R"({"charStats":{"21:0":140},"mockExtCollections":{"stash.same_base":[{"charStats":{"21:0":110}},{"charStats":{"21:0":125}}]}})");
    CHECK(simOut.find("\"ok\":true") != std::string::npos);
    CHECK(simOut.find("\"matched\":true") != std::string::npos);
    CHECK(simOut.find("\"beam\":3") != std::string::npos);

    ++g_pass;
}

// 测试 11：GDIB 联动双核心场景（紫装库存数量 < 5 + Replica 物化求值 OA+DA > 仓库最大值）
void testReplicaMaterializerAndGdibScenarios() {
    struct StoredRep {
        uint64_t id;
        std::string base;
        uint32_t seed;
        float oa;
        float da;
        float racialUndead;
    };

    struct FakeGdibState {
        std::vector<StoredRep> stash;
        bool ready = true;
    };

    class FakeReplicaEvaluator final : public IReplicaEvaluator {
    public:
        explicit FakeReplicaEvaluator(const FakeGdibState& st) : st_(st) {}
        uint32_t materializeCalls = 0;

        bool withReplicaSource(const GdsfItemReplicaV1& replica, SourceCallback cb, void* cbCtx) override {
            ++materializeCalls;
            for (const auto& s : st_.stash) {
                if (s.seed == replica.seed && s.base == (replica.baseRecord ? replica.baseRecord : "")) {
                    MockItem m;
                    m.records[0] = s.base;
                    m.charStats[(21u << 8) | 0u] = s.oa;
                    m.charStats[(23u << 8) | 0u] = s.da;
                    m.racialDamage[1] = s.racialUndead;
                    cb(m, cbCtx);
                    return true;
                }
            }
            return false;
        }

    private:
        const FakeGdibState& st_;
    };

    auto countFn = [](const GdsfItemViewV1* item, const GdsfExtValue*, uint32_t, GdsfExtValue* out, void* ud) -> int32_t {
        auto* st = static_cast<FakeGdibState*>(ud);
        if (!st->ready) return GDSF_EXT_UNAVAILABLE;
        int32_t cnt = 0;
        const std::string base = item && item->baseRecord ? item->baseRecord : "";
        for (const auto& s : st->stash) {
            if (s.base == base) ++cnt;
        }
        out->type = GDSF_VAL_INT32;
        out->i32 = cnt;
        return GDSF_EXT_OK;
    };

    auto sameBaseFn = [](const GdsfItemViewV1* cur, const GdsfExtValue*, uint32_t,
                         GdsfElemVisitorFn visitor, void* vmCtx, void* ud) -> int32_t {
        auto* st = static_cast<FakeGdibState*>(ud);
        if (!st->ready) return GDSF_EXT_UNAVAILABLE;
        const std::string base = cur && cur->baseRecord ? cur->baseRecord : "";
        for (const auto& s : st->stash) {
            if (s.base != base) continue;
            GdsfItemViewV1 view{};
            view.structSize = sizeof(GdsfItemViewV1);
            view.baseRecord = s.base.c_str();
            GdsfItemReplicaV1 rep{};
            rep.structSize = sizeof(GdsfItemReplicaV1);
            rep.stableElemId = s.id;
            rep.baseRecord = s.base.c_str();
            rep.seed = s.seed;
            GdsfExtElemV1 elem{};
            elem.structSize = sizeof(GdsfExtElemV1);
            elem.view = &view;
            elem.replica = &rep;
            if (visitor(&elem, vmCtx) != 0) break;
        }
        return GDSF_EXT_OK;
    };

    FakeGdibState state;
    const GdsfExtArgDesc twoIntArgs[2] = {
        {"scope", "范围", GDSF_VAL_INT32, "0", 0, nullptr},
        {"match_mode", "口径", GDSF_VAL_INT32, "0", 0, nullptr},
    };
    const GdsfExtFnDesc fns[1] = {
        {"count_same_base", "数量", "", "GDIB", 285, GDSF_VAL_INT32, 2, twoIntArgs, countFn, &state},
    };
    const GdsfExtCollectionDesc cols[1] = {
        {"same_base", "同底材集合", "", "GDIB", 285, 2, twoIntArgs, sameBaseFn, &state},
    };
    const GdsfProviderDesc prov = {
        sizeof(GdsfProviderDesc), GDSF_EXT_ABI_VERSION, "stash", "GDIB 装备盒", "1.0.0", "",
        nullptr, 1, fns, 1, cols, &state,
    };

    ExtRegistry reg;
    CHECK(reg.registerProvider(&prov) == 0);
    // 先到先得冲突保护：另一不同实现尝试占用同一标准契约 "stash" 应返回 1 且不覆盖原实现
    const GdsfProviderDesc conflictProv = {
        sizeof(GdsfProviderDesc), GDSF_EXT_ABI_VERSION, "stash", "第三方冲突仓库", "2.0.0", "",
        nullptr, 1, fns, 1, cols, &state,
    };
    CHECK(reg.registerProvider(&conflictProv) == 1);
    // 同一实现幂等刷新应返回 0
    CHECK(reg.registerProvider(&prov) == 0);
    const auto summaries = reg.listProviderSummaries();
    CHECK(summaries.size() == 1 && summaries[0].find("stash") != std::string::npos &&
          summaries[0].find("GDIB") != std::string::npos);

    // 构建包含两条规则的程序（面向标准 "stash" 契约）：
    // Rule 0: item.class == 4 && ext.stash.count_same_base(0, 0) < 5 -> show + LEGENDARY beam
    // Rule 1: (item.oa + item.da) > max_of(ext.stash.same_base(0, 0), e => e.oa + e.da, default: -999999) -> show + MI_DR beam
    SfbinBuilder b;
    const uint16_t cntSlot = b.addExtImport("stash", "count_same_base", GDSF_VAL_INT32, {GDSF_VAL_INT32, GDSF_VAL_INT32});
    const uint16_t colSlot = b.addExtImport("stash", "same_base", GDSF_VAL_COLLECTION, {GDSF_VAL_INT32, GDSF_VAL_INT32});

    // Rule 0
    b.emitOp(Opcode::LOAD_CLASS);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(4);
    b.emitOp(Opcode::CMP_EQ);
    const size_t sc0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK);
    b.emitOp(Opcode::POP);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(0);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(0);
    b.emitOp(Opcode::CALL_EXT); b.emitU16(cntSlot); b.emitU8(2);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(5);
    b.emitOp(Opcode::CMP_LT);
    b.patchJumpHere(sc0);
    const size_t skip0 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::LEGENDARY));
    b.emitOp(Opcode::HALT); b.emitU16(0);
    b.patchJumpHere(skip0);

    // Rule 1: (item.oa + item.da) > max_of(ext.gdib.same_base(0, 0), e => e.oa + e.da, default: -999999)
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(21); b.emitU8(0);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(23); b.emitU8(0);
    b.emitOp(Opcode::ADD_F);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(0);
    b.emitOp(Opcode::PUSH_I32); b.emitI32(0);
    b.emitOp(Opcode::PUSH_NUM); b.emitF64(-999999.0);
    b.emitOp(Opcode::AGG_EXT);
    b.emitU16(colSlot); b.emitU8(2); b.emitU8(static_cast<uint8_t>(AggOp::MAX)); b.emitU16(0); b.emitU8(1);
    b.emitOp(Opcode::CMP_GT);
    const size_t skip1 = b.emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
    b.emitOp(Opcode::SET_ACTION); b.emitU8(0); b.emitU8(static_cast<uint8_t>(VisibilityAction::SHOW));
    b.emitOp(Opcode::SET_ACTION); b.emitU8(1); b.emitU8(static_cast<uint8_t>(BeamStyle::MI_DOUBLE_RARE));
    b.emitOp(Opcode::HALT); b.emitU16(1);
    b.patchJumpHere(skip1);
    b.generalEndPc = static_cast<uint32_t>(b.code.size());

    // Lambda 0: e.oa + e.da
    const uint32_t l0Start = static_cast<uint32_t>(b.code.size());
    b.emitOp(Opcode::SELECT_CTX); b.emitU8(1);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(21); b.emitU8(0);
    b.emitOp(Opcode::LOAD_CHAR_STAT); b.emitU8(23); b.emitU8(0);
    b.emitOp(Opcode::ADD_F);
    b.addLambda(l0Start, static_cast<uint32_t>(b.code.size()));

    const auto bytes = b.build();
    const auto vr = verifyAndLoadSfbin(bytes.data(), bytes.size(), 1);
    CHECK(vr.ok && vr.program != nullptr);
    const auto extTbl = reg.resolveFor(*vr.program);

    const std::string neck = "records/items/gearaccessories/necklaces/c053_necklace.dbr";
    FakeReplicaEvaluator repEval(state);

    // Case 1: 紫装库存 3 件 (< 5) → 命中 Rule 0（显示紫柱），不触发 Rule 1 物化
    state.stash = {
        {1, neck, 101, 80.0f, 60.0f, 10.0f},
        {2, neck, 102, 95.0f, 70.0f, 12.0f},
        {3, neck, 103, 90.0f, 65.0f, 14.0f},
    };
    MockItem dropLeg;
    dropLeg.classification = 4;
    dropLeg.records[0] = neck;
    dropLeg.charStats[(21u << 8) | 0u] = 70.0f;
    dropLeg.charStats[(23u << 8) | 0u] = 50.0f;
    const auto d1 = executeProgram(*vr.program, extTbl.get(), dropLeg, nullptr, &repEval);
    CHECK(d1.matched && d1.matchedRule == 0 && d1.beam == BeamStyle::LEGENDARY);
    CHECK(repEval.materializeCalls == 0);

    // Case 2: 紫装库存达到 5 件（Rule 0 不触发），掉落件 OA+DA = 120 <= max(165) → 不命中
    state.stash.push_back({4, neck, 104, 85.0f, 55.0f, 8.0f});
    state.stash.push_back({5, neck, 105, 88.0f, 60.0f, 9.0f});
    const auto d2 = executeProgram(*vr.program, extTbl.get(), dropLeg, nullptr, &repEval);
    CHECK(!d2.matched);
    CHECK(repEval.materializeCalls == 5);

    // Case 3: 紫装库存 5 件，但掉落件 OA+DA = 180 > max(165) → 命中 Rule 1（特绿双绿强提醒光柱）
    dropLeg.charStats[(21u << 8) | 0u] = 105.0f;
    dropLeg.charStats[(23u << 8) | 0u] = 75.0f;
    const auto d3 = executeProgram(*vr.program, extTbl.get(), dropLeg, nullptr, &repEval);
    CHECK(d3.matched && d3.matchedRule == 1 && d3.beam == BeamStyle::MI_DOUBLE_RARE);

    // Case 4: 蓝装（Rule 0 跳过）且仓库 0 件 → max_of 返回 default(-999999) → 70 > -999999 → 命中 Rule 1
    MockItem dropNewEpic;
    dropNewEpic.classification = 3;
    dropNewEpic.records[0] = "records/items/gearhead/brand_new_epic.dbr";
    dropNewEpic.charStats[(21u << 8) | 0u] = 40.0f;
    dropNewEpic.charStats[(23u << 8) | 0u] = 30.0f;
    const auto d4 = executeProgram(*vr.program, extTbl.get(), dropNewEpic, nullptr, &repEval);
    CHECK(d4.matched && d4.matchedRule == 1 && d4.beam == BeamStyle::MI_DOUBLE_RARE);

    // Case 5: GDIB 未安装 / 未就绪 → 两条规则均安全降级为 Unknown（保守跳过，不崩溃不误隐藏）
    state.ready = false;
    const auto d5 = executeProgram(*vr.program, extTbl.get(), dropLeg, nullptr, &repEval);
    CHECK(!d5.matched && d5.visibility == VisibilityAction::VANILLA);
    const auto d6 = executeProgram(*vr.program, nullptr, dropLeg, nullptr, &repEval);
    CHECK(!d6.matched && d6.visibility == VisibilityAction::VANILLA);

    ++g_pass;
}

// 测试 12：原生纯 C++17 .gdsf 解析器 / 格式化器 / 静态类型检查 / .sfbin 编译器全链路闭环
void testNativeGdsfParserFormatterTypeCheckerAndCompiler() {
    // 1) IM 聊天容错（Markdown 代码围栏 + 全角标点 + 零宽字符）+ 精准规则 + let 公式 + 聚合 default + IEEE-754 括号保留
    const std::string rawGdsf =
        "```gdsf\n"
        "\xEF\xBB\xBF"
        "profile “原生编译测试” {\n"
        "  fallback：vanilla\n"
        "}\n"
        "precision “死亡护卫” @base（“gearaccessories/necklaces/c053_necklace”） @author（“Tester”） {\n"
        "  let score(e) = e.oa + (e.da - 10)\n"
        "  if item.prefix == prefix(\"tagPrefixElem\") && score(item) > max_of(ext.stash.same_base(0, 0), x => score(x), default: -999999) {\n"
        "    show(beam: mi_dr, map: mi_dr)\n"
        "  } else {\n"
        "    hide(beam: none)\n"
        "  }\n"
        "}\n"
        "```";

    const char* catalogMapJson = R"json({
        "tagToPaths": {
            "prefix:tagprefixelem": [
                "records/items/lootaffixes/prefix/b_class017_01.dbr",
                "records/items/lootaffixes/prefix/b_class017_02.dbr"
            ]
        },
        "pathToTag": {
            "prefix:records/items/lootaffixes/prefix/b_class017_01.dbr": "tagPrefixElem",
            "prefix:records/items/lootaffixes/prefix/b_class017_02.dbr": "tagPrefixElem"
        },
        "pathToDisplayName": {
            "records/items/gearaccessories/necklaces/c053_necklace.dbr": "死亡护卫"
        }
    })json";

    const CatalogExpandMap catMap = parseCatalogExpandMapJson(catalogMapJson);
    const auto parsed = parseProfileGdsf(rawGdsf, &catMap, "native_test");
    CHECK(parsed.success);
    CHECK(parsed.value.rules.size() == 1);
    CHECK(parsed.value.rules[0].isPrecision());
    CHECK(parsed.value.rules[0].targetBaseRecord == "records/items/gearaccessories/necklaces/c053_necklace.dbr");

    // 格式化往返确定性 + 保留右操作数减法括号 + 压缩回跨语言稳定 TagKey
    const std::string formatted = formatProfileGdsf(parsed.value, &catMap);
    CHECK(formatted.find("let score(e) = e.oa + (e.da - 10)") != std::string::npos);
    CHECK(formatted.find("prefix(\"tagPrefixElem\")") != std::string::npos);
    const auto reparsed = parseProfileGdsf(formatted, &catMap, "native_test");
    CHECK(reparsed.success);
    CHECK(formatProfileGdsf(reparsed.value, &catMap) == formatted);

    // 2) 直接由纯 C++17 编译器编译 .gdsf -> .sfbin，并 0 警告通过（内置标准 stash 契约）
    const auto comp = compileGdsfText(formatted, nullptr, &catMap, "native_test");
    CHECK(comp.success);
    CHECK(comp.warnings.empty());
    CHECK(comp.precisionRuleCount == 1);
    CHECK(!comp.bytecode.empty());

    // 3) 经由 sim_bridge 按权威属性键 propStats 模拟执行，验证词缀变体展开 + 精准 O(1) + 聚合 + 括号公式全部生效
    const char* simHitJson = R"json({
        "baseRecord": "records/items/gearaccessories/necklaces/c053_necklace.dbr",
        "prefixRecord": "records/items/lootaffixes/prefix/b_class017_02.dbr",
        "propStats": { "oa": 100, "da": 80 },
        "mockExtCollections": {
            "stash.same_base": [
                { "propStats": { "oa": 90, "da": 70 } }
            ]
        }
    })json";
    const std::string simHit = simulateSfbinJson(comp.bytecode.data(), comp.bytecode.size(), simHitJson);
    CHECK(simHit.find("\"ok\":true") != std::string::npos);
    CHECK(simHit.find("\"matched\":true") != std::string::npos);
    CHECK(simHit.find("\"visibility\":1") != std::string::npos);
    CHECK(simHit.find("\"beam\":5") != std::string::npos);

    // 4) 静态类型检查拦截非法表达式（Number >= Bool、参数个数错误）
    const auto badType = parseProfileGdsf("rule \"bad\" { if item.res.fire >= true { show() } }");
    CHECK(!badType.success && !badType.errors.empty());
    const auto badArity = compileGdsfText("rule \"bad\" { if ext.stash.count_same_base(0) < 5 { show() } }");
    CHECK(!badArity.success && !badArity.errors.empty());

    ++g_pass;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--golden") == 0) {
        return runGoldenSfbinTest(argv[2]);
    }
    if (argc == 3 && std::strcmp(argv[1], "--golden-agg") == 0) {
        return runGoldenAggTest(argv[2]);
    }
    testBasicRulesAndShortCircuit();
    testExternalProviderPassThrough();
    testVerifierSecurityRejections();
    testPetConversionAndSkillAugments();
    testPrecisionO1DispatchAndFallthrough();
    testVirtualItemMapPropTable();
    testUnifiedNumberAndArithmetic();
    testBoundedAggregateAndCustomFormulas();
    testReviewRegressionSuite();
    testRuntimeSchemaAndSimBridge();
    testReplicaMaterializerAndGdibScenarios();
    testNativeGdsfParserFormatterTypeCheckerAndCompiler();

    std::printf("vm_tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
