#include "game/item_inspector.h"

#include "game/game_enum_bridge.h"
#include "game/symbols.h"

namespace gdsf {
namespace game {

GameItemInspector::GameItemInspector(const void* item, void* player)
    : item_(item), player_(player) {
    const auto& a = api();
    isEquip_  = isInstanceOf(item_, a.rttiItemEquipment);
    isWeapon_ = isInstanceOf(item_, a.rttiWeapon);
    isShield_ = isInstanceOf(item_, a.rttiWeaponArmorShield);
}

GameItemInspector::~GameItemInspector() {
    const auto& a = api();
    if (charAccReady_ && a.dtorCharAcc) {
        a.dtorCharAcc(&charAcc_);
    }
    for (int i = 0; i < 5; ++i) {
        if (combatAccReady_[i] && a.dtorCombatAcc) {
            a.dtorCombatAcc(&combatAcc_[i]);
        }
    }
    if (skillAccReady_ && a.dtorSkillAcc) {
        a.dtorSkillAcc(&skillAcc_);
    }
    if (convAccReady_ && a.dtorConvAcc) {
        a.dtorConvAcc(&convAcc_);
    }
    if (petCharAccReady_ && a.dtorCharAcc) {
        a.dtorCharAcc(&petCharAcc_);
    }
    for (int i = 0; i < 5; ++i) {
        if (petCombatAccReady_[i] && a.dtorCombatAcc) {
            a.dtorCombatAcc(&petCombatAcc_[i]);
        }
    }
    if (petConvAccReady_ && a.dtorConvAcc) {
        a.dtorConvAcc(&petConvAcc_);
    }
}

int32_t GameItemInspector::getClassification() {
    const auto& a = api();
    const int32_t raw = (item_ && a.getItemClassification) ? a.getItemClassification(item_, true) : 0;
    return gameClassToGdsf(raw);
}

int32_t GameItemInspector::getDropClassification() {
    const auto& a = api();
    if (item_ && a.getDropClassification) {
        return gameClassToGdsf(a.getDropClassification(item_));
    }
    return getClassification();
}

int32_t GameItemInspector::getItemType() {
    if (!item_) return 0;
    using Fn = int32_t (*)(const void*);
    void* const* vt = *reinterpret_cast<void* const* const*>(item_);
    auto fn = vt ? reinterpret_cast<Fn>(vt[kVtItemGetItemType / 8]) : nullptr;
    return fn ? gameItemTypeToGdsf(fn(item_)) : 0;
}

int32_t GameItemInspector::getWeaponType() {
    if (!item_ || !isWeapon_) return 0;
    using Fn = int32_t (*)(const void*);
    void* const* vt = *reinterpret_cast<void* const* const*>(item_);
    auto fn = vt ? reinterpret_cast<Fn>(vt[kVtWeaponGetWeaponType / 8]) : nullptr;
    return fn ? gameWeaponTypeToGdsf(fn(item_)) : 0;
}

int32_t GameItemInspector::getItemLevel() {
    const auto& a = api();
    return (item_ && a.getItemLevel) ? static_cast<int32_t>(a.getItemLevel(item_)) : 0;
}

int32_t GameItemInspector::getReqLevel() {
    const auto& a = api();
    return (item_ && a.getLevelRequirement) ? static_cast<int32_t>(a.getLevelRequirement(item_)) : 0;
}

bool GameItemInspector::hasFlag(vm::ItemFlag flag) {
    if (!item_) return false;
    const auto& a = api();
    const auto& br = activeEnumBridge();
    switch (flag) {
        case vm::ItemFlag::IS_MI:
            return a.getItemClassification && a.getItemClassification(item_, false) == br.gameClassRare;
        case vm::ItemFlag::IS_DOUBLE_RARE:
            return a.getPrefixClassification && a.getSuffixClassification &&
                   a.getPrefixClassification(item_) == br.gameClassRare &&
                   a.getSuffixClassification(item_) == br.gameClassRare;
        case vm::ItemFlag::IS_MI_DOUBLE_RARE:
            return getDropClassification() == gdsf_quality::kMiDoubleRare;
        case vm::ItemFlag::IS_SET: {
            if (!isEquip_) return false;
            const void* setPtr = *reinterpret_cast<void* const*>(
                reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipSetPtr);
            return setPtr != nullptr;
        }
        case vm::ItemFlag::IS_ASCENDED:
            return isEquip_ && a.hasAscendantBonus && a.hasAscendantBonus(item_);
        case vm::ItemFlag::HAS_PET_BONUS:
            return isEquip_ && a.hasPetBonus && a.hasPetBonus(item_);
        case vm::ItemFlag::HAS_MY_MASTERY:
            return isEquip_ && player_ && a.hasMastery && a.hasMastery(item_, player_, true);
        case vm::ItemFlag::HAS_OTHER_MASTERY:
            return isEquip_ && player_ && a.hasMastery && a.hasMastery(item_, player_, false);
        case vm::ItemFlag::IS_2H_MELEE: {
            if (!isWeapon_) return false;
            using Fn = bool (*)(const void*);
            void* const* vt = *reinterpret_cast<void* const* const*>(item_);
            auto fn = vt ? reinterpret_cast<Fn>(vt[kVtWeaponIs2HMelee / 8]) : nullptr;
            return fn ? fn(item_) : false;
        }
        case vm::ItemFlag::HAS_RETALIATION:
            return isEquip_ && a.isRetaliationPresent && a.isRetaliationPresent(item_);
        default:
            return false;
    }
}

void GameItemInspector::ensureReplica() {
    if (replicaLoaded_) return;
    replicaLoaded_ = true;
    const auto& a = api();
    if (!item_ || !a.getItemReplicaInfo) return;

    ItemReplicaInfo rep;
    initEmptyReplica(rep);
    a.getItemReplicaInfo(item_, &rep);

    normRecords_[static_cast<size_t>(vm::RecordKind::BASE)]      = vm::normalizeRecordPath(rep.baseRecord.toStdString());
    normRecords_[static_cast<size_t>(vm::RecordKind::PREFIX)]    = vm::normalizeRecordPath(rep.prefixRecord.toStdString());
    normRecords_[static_cast<size_t>(vm::RecordKind::SUFFIX)]    = vm::normalizeRecordPath(rep.suffixRecord.toStdString());
    normRecords_[static_cast<size_t>(vm::RecordKind::ASCENDANT)] = vm::normalizeRecordPath(rep.ascendant1.toStdString());
    freeReplica(rep);

    if (isEquip_ && a.getItemSetName) {
        const MsvcString* setName = a.getItemSetName(item_);
        if (setName) {
            normRecords_[static_cast<size_t>(vm::RecordKind::SET)] = vm::normalizeRecordPath(setName->toStdString());
        }
    }
}

std::string_view GameItemInspector::getRecordPath(vm::RecordKind kind) {
    ensureReplica();
    const size_t idx = static_cast<size_t>(kind);
    return (idx < 5) ? std::string_view(normRecords_[idx]) : std::string_view();
}

void GameItemInspector::ensureCharAcc() {
    if (charAccReady_) return;
    const auto& a = api();
    if (!isEquip_ || !a.ctorCharAcc || !a.getCharAttributes) return;
    a.ctorCharAcc(&charAcc_);
    a.getCharAttributes(item_, &charAcc_);
    charAccReady_ = true;
}

float GameItemInspector::getCharStat(uint8_t attrType, uint8_t mode) {
    ensureCharAcc();
    if (!charAccReady_) return 0.0f;
    const int32_t gameAttr = gdsfCharAttrToGame(attrType);
    if (gameAttr < 0) return 0.0f;
    const auto& a = api();
    if (mode == 0 && a.charAccGetValue)      return a.charAccGetValue(&charAcc_, gameAttr);
    if (mode == 1 && a.charAccGetModifier)   return a.charAccGetModifier(&charAcc_, gameAttr);
    if (mode == 2 && a.charAccGetMultiplier) return a.charAccGetMultiplier(&charAcc_, gameAttr);
    return 0.0f;
}

void GameItemInspector::ensureCombatAcc(int slotIdx) {
    if (slotIdx < 0 || slotIdx >= 5 || combatAccReady_[slotIdx]) return;
    const auto& a = api();
    if (!isEquip_ || !a.ctorCombatAcc) return;
    a.ctorCombatAcc(&combatAcc_[slotIdx]);
    switch (slotIdx) {
        case 0: if (a.getOffensiveDamageAttributes)   a.getOffensiveDamageAttributes(item_, &combatAcc_[0], 1.0f); break;
        case 1: if (a.getOffensiveModifierAttributes) a.getOffensiveModifierAttributes(item_, &combatAcc_[1]); break;
        case 2: if (a.getDefenseAttributes)           a.getDefenseAttributes(item_, &combatAcc_[2]); break;
        case 3: if (a.getRetaliationAttributes)       a.getRetaliationAttributes(item_, &combatAcc_[3], 1.0f); break;
        case 4: if (a.getRetaliationModifierAttributes) a.getRetaliationModifierAttributes(item_, &combatAcc_[4]); break;
        default: break;
    }
    combatAccReady_[slotIdx] = true;
}

namespace {
inline bool isElementalResOrDmg(uint8_t combatType) {
    return combatType == gdsf_combat::kCold || combatType == gdsf_combat::kFire || combatType == gdsf_combat::kLightning;
}
inline bool isStandardRes(uint8_t combatType) {
    return combatType == gdsf_combat::kPhysical || combatType == gdsf_combat::kPierce ||
           combatType == gdsf_combat::kCold || combatType == gdsf_combat::kFire ||
           combatType == gdsf_combat::kPoison || combatType == gdsf_combat::kLightning ||
           combatType == gdsf_combat::kVitality || combatType == gdsf_combat::kChaos ||
           combatType == gdsf_combat::kAether || combatType == gdsf_combat::kBleeding;
}
}  // namespace

float GameItemInspector::readDefenseCap(const void* combatAccPtr, uint8_t combatType) {
    const auto& a = api();
    const int32_t gameType = gdsfCombatAttrToGame(combatType);
    if (!combatAccPtr || gameType < 0 || !a.combatAccGetDefenseModVec || !a.vtableDefenseCap) return 0.0f;
    struct RawVec { void** begin; void** end; void** cap; };
    const auto* vec = reinterpret_cast<const RawVec*>(a.combatAccGetDefenseModVec(combatAccPtr));
    if (!vec || !vec->begin || vec->end <= vec->begin) return 0.0f;
    const size_t count = static_cast<size_t>(vec->end - vec->begin);
    if (count > 256) return 0.0f;

    using GetTypeFn = int32_t (*)(const void*);
    using GetMinMaxFn = void (*)(void*, float*, float*);
    float total = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        void* attr = vec->begin[i];
        if (!attr) continue;
        void* const* vt = *reinterpret_cast<void* const* const*>(attr);
        if (vt != reinterpret_cast<void* const*>(a.vtableDefenseCap)) continue;
        auto getType = reinterpret_cast<GetTypeFn>(vt[0x10 / 8]);
        auto getMinMax = reinterpret_cast<GetMinMaxFn>(vt[0x78 / 8]);
        if (!getType || !getMinMax) continue;
        if (getType(attr) == gameType) {
            float mn = 0.0f, mx = 0.0f;
            getMinMax(attr, &mn, &mx);
            total += mn;
        }
    }
    return total;
}

float GameItemInspector::readDefenseDur(const void* combatAccPtr, uint8_t combatType) {
    const auto& a = api();
    const int32_t gameType = gdsfCombatAttrToGame(combatType);
    if (!combatAccPtr || gameType < 0 || !a.combatAccGetDefenseVec) return 0.0f;
    struct RawVec { void** begin; void** end; void** cap; };
    const auto* vec = reinterpret_cast<const RawVec*>(a.combatAccGetDefenseVec(combatAccPtr));
    if (!vec || !vec->begin || vec->end <= vec->begin) return 0.0f;
    const size_t count = static_cast<size_t>(vec->end - vec->begin);
    if (count > 256) return 0.0f;

    using GetTypeFn = int32_t (*)(const void*);
    using GetTotalDefFn = void (*)(const void*, float*, float*);
    float total = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const void* attr = vec->begin[i];
        if (!attr) continue;
        void* const* vt = *reinterpret_cast<void* const* const*>(attr);
        if (!vt) continue;
        auto getType = reinterpret_cast<GetTypeFn>(vt[0x10 / 8]);
        auto getDef  = reinterpret_cast<GetTotalDefFn>(vt[0x50 / 8]);
        if (!getType || !getDef) continue;
        if (getType(attr) == gameType) {
            float absOut = 0.0f, durOut = 0.0f;
            getDef(attr, &absOut, &durOut);
            total += durOut;
        }
    }
    return total;
}

float GameItemInspector::readCombatFromAcc(bool isPet, vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType) {
    const auto& a = api();
    const int32_t gType = gdsfCombatAttrToGame(combatType);
    const int32_t gDmg  = gdsfDamageTypeToGame(dmgType);
    if (gType < 0 || gDmg < 0) return 0.0f;
    auto getAcc = [&](int slotIdx) -> void* {
        if (isPet) {
            ensurePetCombatAcc(slotIdx);
            return petCombatAccReady_[slotIdx] ? &petCombatAcc_[slotIdx] : nullptr;
        }
        ensureCombatAcc(slotIdx);
        return combatAccReady_[slotIdx] ? &combatAcc_[slotIdx] : nullptr;
    };

    switch (domain) {
        case vm::CombatDomain::OFFENSE_MIN:
        case vm::CombatDomain::OFFENSE_MAX: {
            void* acc = getAcc(0);
            if (!acc || !a.combatAccGetMinMaxDamage) return 0.0f;
            float mn = 0.0f, mx = 0.0f;
            a.combatAccGetMinMaxDamage(acc, &mn, &mx, gType, 1.0f, gDmg);
            return (domain == vm::CombatDomain::OFFENSE_MIN) ? mn : mx;
        }
        case vm::CombatDomain::OFFENSE_MOD: {
            void* acc = getAcc(1);
            if (!acc || !a.combatAccGetTotalDamageMod) return 0.0f;
            return a.combatAccGetTotalDamageMod(acc, player_, gType, gDmg);
        }
        case vm::CombatDomain::OFFENSE_MOD_EFFECTIVE: {
            void* acc = getAcc(1);
            if (!acc || !a.combatAccGetTotalDamageMod) return 0.0f;
            float sum = a.combatAccGetTotalDamageMod(acc, player_, gType, gDmg);
            const int32_t gAbs  = gdsfDamageTypeToGame(1);
            const int32_t gElem = gdsfCombatAttrToGame(gdsf_combat::kElemental);
            const int32_t gAll  = gdsfCombatAttrToGame(gdsf_combat::kAll);
            if (combatType != gdsf_combat::kElemental && dmgType == 1 && isElementalResOrDmg(combatType) && gElem >= 0 && gAbs >= 0) {
                sum += a.combatAccGetTotalDamageMod(acc, player_, gElem, gAbs);
            }
            if (combatType != gdsf_combat::kAll && combatType != gdsf_combat::kCritDamage && gAll >= 0 && gAbs >= 0) {
                sum += a.combatAccGetTotalDamageMod(acc, player_, gAll, gAbs);
            }
            return sum;
        }
        case vm::CombatDomain::DEFENSE: {
            void* acc = getAcc(2);
            if (!acc || !a.combatAccGetTotalDefense) return 0.0f;
            return a.combatAccGetTotalDefense(acc, gType);
        }
        case vm::CombatDomain::DEFENSE_EFFECTIVE: {
            void* acc = getAcc(2);
            if (!acc || !a.combatAccGetTotalDefense) return 0.0f;
            float sum = a.combatAccGetTotalDefense(acc, gType);
            const int32_t gElem = gdsfCombatAttrToGame(gdsf_combat::kElemental);
            const int32_t gAll  = gdsfCombatAttrToGame(gdsf_combat::kAll);
            if (combatType != gdsf_combat::kElemental && isElementalResOrDmg(combatType) && gElem >= 0) {
                sum += a.combatAccGetTotalDefense(acc, gElem);
            }
            if (combatType != gdsf_combat::kAll && isStandardRes(combatType) && gAll >= 0) {
                sum += a.combatAccGetTotalDefense(acc, gAll);
            }
            return sum;
        }
        case vm::CombatDomain::DEFENSE_MOD: {
            void* acc = getAcc(2);
            if (!acc || !a.combatAccGetTotalDefenseMod) return 0.0f;
            return a.combatAccGetTotalDefenseMod(acc, gType);
        }
        case vm::CombatDomain::DEFENSE_CAP: {
            void* acc = getAcc(2);
            return acc ? readDefenseCap(acc, combatType) : 0.0f;
        }
        case vm::CombatDomain::DEFENSE_CAP_EFFECTIVE: {
            void* acc = getAcc(2);
            if (!acc) return 0.0f;
            float sum = readDefenseCap(acc, combatType);
            if (combatType != gdsf_combat::kAllMaxResist && isStandardRes(combatType)) {
                sum += readDefenseCap(acc, gdsf_combat::kAllMaxResist);
            }
            return sum;
        }
        case vm::CombatDomain::RETAL_MIN: {
            void* acc = getAcc(3);
            if (!acc || !a.combatAccGetMinMaxDamage) return 0.0f;
            float mn = 0.0f, mx = 0.0f;
            a.combatAccGetMinMaxDamage(acc, &mn, &mx, gType, 1.0f, gDmg);
            return mn;
        }
        case vm::CombatDomain::RETAL_MOD: {
            void* acc = getAcc(4);
            if (!acc || !a.combatAccGetTotalDamageMod) return 0.0f;
            return a.combatAccGetTotalDamageMod(acc, player_, gType, gDmg);
        }
        case vm::CombatDomain::OFFENSE_DUR_MOD: {
            void* acc = getAcc(1);
            if (!acc || !a.combatAccGetTotalDurMod) return 0.0f;
            return a.combatAccGetTotalDurMod(acc, player_, gType);
        }
        case vm::CombatDomain::DEFENSE_DUR: {
            void* acc = getAcc(2);
            return acc ? readDefenseDur(acc, combatType) : 0.0f;
        }
        default:
            return 0.0f;
    }
}

float GameItemInspector::getCombatStat(vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType) {
    return readCombatFromAcc(false, domain, combatType, dmgType);
}

void GameItemInspector::ensurePetCharAcc() {
    if (petCharAccReady_) return;
    const auto& a = api();
    if (!isEquip_ || !a.ctorCharAcc) return;
    struct RawVec { void** begin; void** end; void** cap; };
    const auto* pbs = reinterpret_cast<const RawVec*>(
        reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipPetBonuses);
    if (!pbs->begin || pbs->end <= pbs->begin) return;
    const size_t cnt = static_cast<size_t>(pbs->end - pbs->begin);
    if (cnt > 64) return;

    a.ctorCharAcc(&petCharAcc_);
    using AddAttrFn = void (*)(const void* attrSet, void* acc, uint32_t level, float scale);
    for (size_t i = 0; i < cnt; ++i) {
        const void* pb = pbs->begin[i];
        if (!pb) continue;
        const void* attrSet = reinterpret_cast<const uint8_t*>(pb) + 0x28;
        void* const* vt = *reinterpret_cast<void* const* const*>(attrSet);
        auto fn = vt ? reinterpret_cast<AddAttrFn>(vt[0x20 / 8]) : nullptr;
        if (fn) fn(attrSet, &petCharAcc_, 0, 1.0f);
    }
    petCharAccReady_ = true;
}

float GameItemInspector::getPetCharStat(uint8_t attrType, uint8_t mode) {
    ensurePetCharAcc();
    if (!petCharAccReady_) return 0.0f;
    const int32_t gameAttr = gdsfCharAttrToGame(attrType);
    if (gameAttr < 0) return 0.0f;
    const auto& a = api();
    if (mode == 0 && a.charAccGetValue)      return a.charAccGetValue(&petCharAcc_, gameAttr);
    if (mode == 1 && a.charAccGetModifier)   return a.charAccGetModifier(&petCharAcc_, gameAttr);
    if (mode == 2 && a.charAccGetMultiplier) return a.charAccGetMultiplier(&petCharAcc_, gameAttr);
    return 0.0f;
}

void GameItemInspector::ensurePetCombatAcc(int slotIdx) {
    if (slotIdx < 0 || slotIdx >= 5 || petCombatAccReady_[slotIdx]) return;
    const auto& a = api();
    if (!isEquip_ || !a.ctorCombatAcc) return;
    struct RawVec { void** begin; void** end; void** cap; };
    const auto* pbs = reinterpret_cast<const RawVec*>(
        reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipPetBonuses);
    if (!pbs->begin || pbs->end <= pbs->begin) return;
    const size_t cnt = static_cast<size_t>(pbs->end - pbs->begin);
    if (cnt > 64) return;

    // PetBonus+0x28 虚表槽位（ContributePetBonus* 反汇编实证）
    static constexpr size_t kPetVtSlot[5] = {0x30, 0x38, 0x50, 0x40, 0x48};
    a.ctorCombatAcc(&petCombatAcc_[slotIdx]);
    using AddAttrFn = void (*)(const void* attrSet, void* acc, uint32_t level, float scale);
    for (size_t i = 0; i < cnt; ++i) {
        const void* pb = pbs->begin[i];
        if (!pb) continue;
        const void* attrSet = reinterpret_cast<const uint8_t*>(pb) + 0x28;
        void* const* vt = *reinterpret_cast<void* const* const*>(attrSet);
        auto fn = vt ? reinterpret_cast<AddAttrFn>(vt[kPetVtSlot[slotIdx] / 8]) : nullptr;
        if (fn) fn(attrSet, &petCombatAcc_[slotIdx], 0, 1.0f);
    }
    petCombatAccReady_[slotIdx] = true;
}

float GameItemInspector::getPetCombatStat(vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType) {
    return readCombatFromAcc(true, domain, combatType, dmgType);
}

void GameItemInspector::ensureConvAcc() {
    if (convAccReady_) return;
    const auto& a = api();
    if (!isEquip_ || !a.ctorConvAcc || !a.getConversionAttributes) return;
    a.ctorConvAcc(&convAcc_);
    a.getConversionAttributes(item_, &convAcc_);
    convAccReady_ = true;
}

void GameItemInspector::ensurePetConvAcc() {
    if (petConvAccReady_) return;
    const auto& a = api();
    if (!isEquip_ || !a.ctorConvAcc) return;
    struct RawVec { void** begin; void** end; void** cap; };
    const auto* pbs = reinterpret_cast<const RawVec*>(
        reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipPetBonuses);
    if (!pbs->begin || pbs->end <= pbs->begin) return;
    const size_t cnt = static_cast<size_t>(pbs->end - pbs->begin);
    if (cnt > 64) return;

    a.ctorConvAcc(&petConvAcc_);
    using AddConvFn = void (*)(const void* attrSet, void* acc, uint32_t level, float scale);
    for (size_t i = 0; i < cnt; ++i) {
        const void* pb = pbs->begin[i];
        if (!pb) continue;
        const void* attrSet = reinterpret_cast<const uint8_t*>(pb) + 0x28;
        void* const* vt = *reinterpret_cast<void* const* const*>(attrSet);
        auto fn = vt ? reinterpret_cast<AddConvFn>(vt[0x58 / 8]) : nullptr;
        if (fn) fn(attrSet, &petConvAcc_, 0, 1.0f);
    }
    petConvAccReady_ = true;
}

float GameItemInspector::readConversionSum(const void* convAccPtr, uint8_t fromType, uint8_t toType) {
    if (!convAccPtr) return 0.0f;
    const int32_t gFrom = gdsfCombatAttrToGame(fromType);
    const int32_t gTo   = gdsfCombatAttrToGame(toType);
    if (gFrom < 0 || gTo < 0) return 0.0f;
    struct ConvVec { ConversionData** begin; ConversionData** end; ConversionData** cap; };
    const auto* vec = reinterpret_cast<const ConvVec*>(convAccPtr);
    if (!vec->begin || vec->end <= vec->begin) return 0.0f;
    const size_t cnt = static_cast<size_t>(vec->end - vec->begin);
    if (cnt > 64) return 0.0f;

    float sum = 0.0f;
    for (size_t i = 0; i < cnt; ++i) {
        const ConversionData* d = vec->begin[i];
        if (!d || d->fromType != gFrom) continue;
        if (!d->begin || d->end <= d->begin) continue;
        const size_t tcnt = static_cast<size_t>(d->end - d->begin);
        if (tcnt > 64) continue;
        for (size_t j = 0; j < tcnt; ++j) {
            if (d->begin[j].toType == gTo) {
                sum += d->begin[j].percentage;
            }
        }
    }
    return sum;
}

float GameItemInspector::getConversion(uint8_t scope, uint8_t fromType, uint8_t toType) {
    if (scope == 1) {
        ensurePetConvAcc();
        return petConvAccReady_ ? readConversionSum(&petConvAcc_, fromType, toType) : 0.0f;
    }
    ensureConvAcc();
    return convAccReady_ ? readConversionSum(&convAcc_, fromType, toType) : 0.0f;
}

namespace {
bool matchRaceId(const std::string& raceStr, uint8_t raceId) {
    switch (raceId) {
        case 1:  return raceStr == "Race001";
        case 2:  return raceStr == "Race002";
        case 3:  return raceStr == "Race003" || raceStr == "Aetherial";
        case 4:  return raceStr == "Race004";
        case 5:  return raceStr == "Race005";
        case 7:  return raceStr == "Race007";
        case 8:  return raceStr == "Race008";
        case 9:  return raceStr == "Race009";
        case 12: return raceStr == "Race012";
        default: return false;
    }
}
}  // namespace

float GameItemInspector::getRacialDamage(uint8_t raceId) {
    if (!isEquip_ || !item_) return 0.0f;
    struct RawVec { const RacialBonusRaw* const* begin; const RacialBonusRaw* const* end; const RacialBonusRaw* const* cap; };
    const auto* rbs = reinterpret_cast<const RawVec*>(
        reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipRacialBonuses);
    if (!rbs->begin || rbs->end <= rbs->begin) return 0.0f;
    const size_t cnt = static_cast<size_t>(rbs->end - rbs->begin);
    if (cnt > 64) return 0.0f;

    if (raceId == 0) {
        // 任意种族：计算各活跃种族累计值并取最大值
        static constexpr uint8_t kActiveRaces[] = {1, 2, 3, 4, 5, 7, 8, 9, 12};
        float best = 0.0f;
        for (uint8_t rid : kActiveRaces) {
            float v = getRacialDamage(rid);
            if (v > best) best = v;
        }
        return best;
    }

    float sum = 0.0f;
    for (size_t i = 0; i < cnt; ++i) {
        const RacialBonusRaw* rb = rbs->begin[i];
        if (!rb || !rb->racesBegin || rb->racesEnd <= rb->racesBegin) continue;
        if (!rb->pctDmgBegin || rb->pctDmgEnd <= rb->pctDmgBegin) continue;
        const size_t rcnt = static_cast<size_t>(rb->racesEnd - rb->racesBegin);
        if (rcnt > 32) continue;
        bool matched = false;
        for (size_t j = 0; j < rcnt; ++j) {
            if (matchRaceId(rb->racesBegin[j].toStdString(), raceId)) {
                matched = true;
                break;
            }
        }
        if (matched) {
            sum += rb->pctDmgBegin[0];
        }
    }
    return sum;
}

int32_t GameItemInspector::getAllSkillAugment() {
    if (!isEquip_ || !item_) return 0;
    const uint8_t* aug = reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipSkillAugment;
    const uint32_t* begin = *reinterpret_cast<uint32_t* const*>(aug + 0x38);
    const uint32_t* end   = *reinterpret_cast<uint32_t* const*>(aug + 0x40);
    if (!begin || end <= begin) return 0;
    return static_cast<int32_t>(begin[0]);
}

int32_t GameItemInspector::getSkillAugmentForSet(
    vm::SkillAugmentMode mode, const vm::CompiledProgram& prog, uint16_t setIdx) {
    if (!isEquip_ || !item_) return 0;

    if (mode == vm::SkillAugmentMode::MASTERY_SET || mode == vm::SkillAugmentMode::SKILL_SET) {
        const uint8_t* aug = reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipSkillAugment;
        const size_t vecOff = (mode == vm::SkillAugmentMode::SKILL_SET) ? 0x08 : 0x20;
        const auto* begin = *reinterpret_cast<const SkillAugmentEntry* const*>(aug + vecOff);
        const auto* end   = *reinterpret_cast<const SkillAugmentEntry* const*>(aug + vecOff + 0x08);
        if (!begin || end <= begin) return 0;
        const size_t cnt = static_cast<size_t>(end - begin);
        if (cnt > 64) return 0;

        int32_t total = 0;
        for (size_t i = 0; i < cnt; ++i) {
            const auto& e = begin[i];
            if (!e.levelsBegin || e.levelsEnd <= e.levelsBegin) continue;
            const std::string norm = vm::normalizeRecordPath(e.record.toStdString());
            if (!norm.empty() && prog.matchRecordSet(setIdx, norm, vm::fnv1a64(norm))) {
                total += static_cast<int32_t>(e.levelsBegin[0]);
            }
        }
        return total;
    }

    if (mode == vm::SkillAugmentMode::HAS_SKILL_MOD_SET) {
        // ItemEquipment+0x1528: MSVC std::map<std::string, ItemSkillModifierInfo>
        struct RbNode {
            RbNode*    left;
            RbNode*    parent;
            RbNode*    right;
            uint8_t    color;
            uint8_t    isnil;
            uint8_t    pad[6];
            MsvcString key;
        };
        const uint8_t* mapPtr = reinterpret_cast<const uint8_t*>(item_) + kOffItemEquipSkillModifiers;
        const RbNode* head = *reinterpret_cast<const RbNode* const*>(mapPtr);
        const size_t  sz   = *reinterpret_cast<const size_t*>(mapPtr + 0x08);
        if (!head || sz == 0 || sz > 64) return 0;

        // 中序遍历（使用显式固定栈，零堆分配、上限 64 步保证必停）
        const RbNode* stack[64];
        int top = 0;
        const RbNode* cur = head->parent;  // MSVC _Myhead->_Parent is root
        int visited = 0;
        while ((cur && !cur->isnil) || top > 0) {
            while (cur && !cur->isnil && top < 64) {
                stack[top++] = cur;
                cur = cur->left;
            }
            if (top <= 0) break;
            cur = stack[--top];
            if (++visited > 64) break;
            const std::string norm = vm::normalizeRecordPath(cur->key.toStdString());
            if (!norm.empty() && prog.matchRecordSet(setIdx, norm, vm::fnv1a64(norm))) {
                return 1;
            }
            cur = cur->right;
        }
    }

    return 0;
}

void GameItemInspector::ensureSkillAcc() {
    if (skillAccReady_) return;
    const auto& a = api();
    if (!isEquip_ || !a.ctorSkillAcc || !a.getSkillAttributes) return;
    a.ctorSkillAcc(&skillAcc_);
    a.getSkillAttributes(item_, &skillAcc_);
    skillAccReady_ = true;
}

float GameItemInspector::getSkillStat(uint8_t skillAttrType, uint8_t isMod) {
    ensureSkillAcc();
    const auto& a = api();
    const int32_t gSkill = gdsfSkillAttrToGame(skillAttrType);
    if (!skillAccReady_ || gSkill < 0 || !a.skillAccGetValue) return 0.0f;
    return a.skillAccGetValue(&skillAcc_, gSkill, isMod != 0);
}

float GameItemInspector::getShieldStat(uint8_t field) {
    if (!isShield_) return 0.0f;
    const auto& a = api();
    switch (field) {
        case 0: return a.getShieldBlockChance ? a.getShieldBlockChance(item_) : 0.0f;
        case 1: return a.getShieldDefense ? a.getShieldDefense(item_) : 0.0f;
        case 2: return a.getShieldAbsorption ? a.getShieldAbsorption(item_) : 0.0f;
        case 3: return a.getShieldRecoveryTime ? static_cast<float>(a.getShieldRecoveryTime(item_)) : 0.0f;
        default: return 0.0f;
    }
}

void GameItemInspector::fillItemView(GdsfItemViewV1& v) {
    ensureReplica();
    const auto& a = api();
    v.objectId = (item_ && a.getObjectId) ? a.getObjectId(item_) : 0;
    v.classification = getClassification();
    v.dropClassification = getDropClassification();
    v.itemLevel = getItemLevel();
    v.reqLevel = getReqLevel();
    v.itemType = getItemType();
    v.weaponType = getWeaponType();
    v.isHardcore = (player_ && a.isHardcore && a.isHardcore(player_)) ? 1 : 0;
    v.isMI = hasFlag(vm::ItemFlag::IS_MI) ? 1 : 0;
    v.isSet = hasFlag(vm::ItemFlag::IS_SET) ? 1 : 0;
    v.isAscended = hasFlag(vm::ItemFlag::IS_ASCENDED) ? 1 : 0;
    v.baseRecord = normRecords_[static_cast<size_t>(vm::RecordKind::BASE)].c_str();
    v.prefixRecord = normRecords_[static_cast<size_t>(vm::RecordKind::PREFIX)].c_str();
    v.suffixRecord = normRecords_[static_cast<size_t>(vm::RecordKind::SUFFIX)].c_str();
    v.setRecord = normRecords_[static_cast<size_t>(vm::RecordKind::SET)].c_str();
    v.modName = "";
}

}  // namespace game
}  // namespace gdsf
