#include "vm/prop_table.h"

#include <mutex>
#include <unordered_map>

#include "vm/runtime_schema.h"

namespace gdsf {
namespace vm {
namespace {

VmValue readClass(IItemDataSource& it, uint32_t, uint32_t, uint32_t) {
    return VmValue::makeI32(it.getClassification());
}
VmValue readDropClass(IItemDataSource& it, uint32_t, uint32_t, uint32_t) {
    return VmValue::makeI32(it.getDropClassification());
}
VmValue readItemType(IItemDataSource& it, uint32_t, uint32_t, uint32_t) {
    return VmValue::makeI32(it.getItemType());
}
VmValue readWeaponType(IItemDataSource& it, uint32_t, uint32_t, uint32_t) {
    return VmValue::makeI32(it.getWeaponType());
}
VmValue readItemLevel(IItemDataSource& it, uint32_t, uint32_t, uint32_t) {
    return VmValue::makeI32(it.getItemLevel());
}
VmValue readReqLevel(IItemDataSource& it, uint32_t, uint32_t, uint32_t) {
    return VmValue::makeI32(it.getReqLevel());
}
VmValue readFlag(IItemDataSource& it, uint32_t flagId, uint32_t, uint32_t) {
    return VmValue::makeBool(it.hasFlag(static_cast<ItemFlag>(flagId)));
}
VmValue readChar(IItemDataSource& it, uint32_t attrType, uint32_t mode, uint32_t) {
    return VmValue::makeF32(it.getCharStat(static_cast<uint8_t>(attrType), static_cast<uint8_t>(mode)));
}
VmValue readCombat(IItemDataSource& it, uint32_t domain, uint32_t combatType, uint32_t dmgType) {
    return VmValue::makeF32(it.getCombatStat(
        static_cast<CombatDomain>(domain), static_cast<uint8_t>(combatType), static_cast<uint8_t>(dmgType)));
}
VmValue readSkillStat(IItemDataSource& it, uint32_t skillType, uint32_t isMod, uint32_t) {
    return VmValue::makeF32(it.getSkillStat(static_cast<uint8_t>(skillType), static_cast<uint8_t>(isMod)));
}
VmValue readShield(IItemDataSource& it, uint32_t field, uint32_t, uint32_t) {
    return VmValue::makeF32(it.getShieldStat(static_cast<uint8_t>(field)));
}
VmValue readPetChar(IItemDataSource& it, uint32_t attrType, uint32_t mode, uint32_t) {
    return VmValue::makeF32(it.getPetCharStat(static_cast<uint8_t>(attrType), static_cast<uint8_t>(mode)));
}
VmValue readPetCombat(IItemDataSource& it, uint32_t domain, uint32_t combatType, uint32_t dmgType) {
    return VmValue::makeF32(it.getPetCombatStat(
        static_cast<CombatDomain>(domain), static_cast<uint8_t>(combatType), static_cast<uint8_t>(dmgType)));
}
VmValue readConv(IItemDataSource& it, uint32_t scope, uint32_t fromType, uint32_t toType) {
    return VmValue::makeF32(it.getConversion(
        static_cast<uint8_t>(scope), static_cast<uint8_t>(fromType), static_cast<uint8_t>(toType)));
}
VmValue readAllSkills(IItemDataSource& it, uint32_t, uint32_t, uint32_t) {
    return VmValue::makeI32(it.getAllSkillAugment());
}
VmValue readRacialDmg(IItemDataSource& it, uint32_t raceId, uint32_t, uint32_t) {
    return VmValue::makeF32(it.getRacialDamage(static_cast<uint8_t>(raceId)));
}

PropGetterFn getterForBinding(PropBindingKind kind) {
    switch (kind) {
        case PropBindingKind::ITEM_CLASS:  return &readClass;
        case PropBindingKind::DROP_CLASS:  return &readDropClass;
        case PropBindingKind::ITEM_TYPE:   return &readItemType;
        case PropBindingKind::WEAPON_TYPE: return &readWeaponType;
        case PropBindingKind::ITEM_LEVEL:  return &readItemLevel;
        case PropBindingKind::REQ_LEVEL:   return &readReqLevel;
        case PropBindingKind::FLAG:        return &readFlag;
        case PropBindingKind::CHAR_STAT:   return &readChar;
        case PropBindingKind::COMBAT_STAT: return &readCombat;
        case PropBindingKind::SKILL_STAT:  return &readSkillStat;
        case PropBindingKind::SHIELD_STAT: return &readShield;
        case PropBindingKind::PET_CHAR:    return &readPetChar;
        case PropBindingKind::PET_COMBAT:  return &readPetCombat;
        case PropBindingKind::CONVERSION:  return &readConv;
        case PropBindingKind::ALL_SKILLS:  return &readAllSkills;
        case PropBindingKind::RACIAL_DMG:  return &readRacialDmg;
    }
    return nullptr;
}

// 100% 由 runtime_schema.cpp 权威属性表自动构建分发表，根除执行表与描述表漂移的可能
const std::unordered_map<uint64_t, PropBinding>& getStaticPropTable() {
    static const std::unordered_map<uint64_t, PropBinding> table = []() {
        std::unordered_map<uint64_t, PropBinding> m;
        const auto& props = getBuiltinPropDescriptors();
        m.reserve(props.size() * 2);
        for (const auto& p : props) {
            PropGetterFn fn = getterForBinding(p.binding);
            if (!fn) continue;
            m[fnv1a64(p.key)] = PropBinding{fn, p.a, p.b, p.c};
        }
        return m;
    }();
    return table;
}

std::mutex g_dynPropMutex;
std::unordered_map<uint64_t, PropBinding> g_dynProps;

}  // namespace

void registerDynamicItemProp(std::string_view key, PropBinding binding) {
    if (!binding.getter || key.empty()) return;
    std::lock_guard<std::mutex> lock(g_dynPropMutex);
    g_dynProps[fnv1a64(key)] = binding;
}

void clearDynamicItemProps() {
    std::lock_guard<std::mutex> lock(g_dynPropMutex);
    g_dynProps.clear();
}

VmValue lookupVirtualItemProp(uint64_t keyHash, IItemDataSource& item) {
    GdsfExtValue extOv{};
    if (item.tryReadDynamicProp(keyHash, extOv)) {
        switch (extOv.type) {
            case GDSF_VAL_BOOL:    return VmValue::makeBool(extOv.b != 0);
            case GDSF_VAL_INT32:   return VmValue::makeNumber(static_cast<double>(extOv.i32));
            case GDSF_VAL_FLOAT32: return VmValue::makeNumber(static_cast<double>(extOv.f32));
            case GDSF_VAL_FLOAT64: return VmValue::makeNumber(extOv.f64);
            case GDSF_VAL_STRING:  return VmValue::makeStr(extOv.str);
            default: break;
        }
    }

    const auto& st = getStaticPropTable();
    auto it = st.find(keyHash);
    if (it != st.end() && it->second.getter) {
        const auto& b = it->second;
        return b.getter(item, b.a, b.b, b.c);
    }

    PropBinding dyn{};
    {
        std::lock_guard<std::mutex> lock(g_dynPropMutex);
        auto dit = g_dynProps.find(keyHash);
        if (dit != g_dynProps.end()) {
            dyn = dit->second;
        }
    }
    if (dyn.getter) {
        return dyn.getter(item, dyn.a, dyn.b, dyn.c);
    }
    return VmValue::makeUnknown();
}

}  // namespace vm
}  // namespace gdsf
