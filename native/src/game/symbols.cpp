#include "game/symbols.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>

#include "app/logger.h"
#include "vm/runtime_schema.h"

namespace gdsf {
namespace game {

namespace {

Api g_api{};

const SymDef kSymbols[] = {
    // ---- Game.dll: GameEngine / Player
    {"Game.dll", "?gGameEngine@GAME@@3PEAVGameEngine@1@EA", 0, true, true, (void**)&g_api.gGameEngine},
    {"Game.dll", "?Update@GameEngine@GAME@@QEAAXH@Z", 0, true, false, (void**)&g_api.update},
    {"Game.dll", "?GetMainPlayer@GameEngine@GAME@@QEBAPEAVPlayer@2@XZ", 0, true, false, (void**)&g_api.getMainPlayer},
    {"Game.dll", "?IsHardcore@Player@GAME@@QEBA_NXZ", 0, false, false, (void**)&g_api.isHardcore},
    {"Game.dll", "?SetLootFilterDefaults@Player@GAME@@QEAAXXZ", 0, false, false, (void**)&g_api.setLootFilterDefaults},
    {"Game.dll", "?GetPlayerCharacterClass@Player@GAME@@QEBA?AW4PlayerCharacterClassType@2@XZ", 0, false, false, (void**)&g_api.getPlayerCharacterClass},
    {"Game.dll", "?GetSkillManager@Character@GAME@@QEBAAEBVSkillManager@2@XZ", 0, false, false, (void**)&g_api.getSkillManager},
    {"Game.dll", "?GetNumMasteryPoints@SkillManager@GAME@@QEBAIXZ", 0, false, false, (void**)&g_api.getNumMasteryPoints},

    // ---- Game.dll: Item 过滤 / 光柱 / 小地图 / 基础信息
    {"Game.dll", "?PassLootFilter@Item@GAME@@QEBA_NW4ItemIgnore@InGameUIActorCapture@2@@Z", 0, true, false, (void**)&g_api.passLootFilter},
    {"Game.dll", "?CreateBeamLoop@Item@GAME@@IEAAXXZ", 0, true, false, (void**)&g_api.createBeamLoop},
    {"Game.dll", "?CreateBeamEnd@Item@GAME@@IEAAXXZ", 0, false, false, (void**)&g_api.createBeamEnd},
    {"Game.dll", "?ToggleLootBeam@Item@GAME@@QEAAX_N@Z", 0, true, false, (void**)&g_api.toggleLootBeam},
    {"Game.dll", "?AppendDetailMapData@Item@GAME@@UEAAXAEAV?$vector@UMinimapGameNugget@GAME@@@mem@@@Z", 0, true, false, (void**)&g_api.appendDetailMapData},
    {"Game.dll", "?OnPickup@Item@GAME@@UEAAXPEAVCharacter@2@@Z", 0, false, false, (void**)&g_api.onPickup},
    {"Game.dll", "?PlayDropSound@Item@GAME@@UEAAXXZ", 0, false, false, (void**)&g_api.playDropSound},

    {"Game.dll", "?GetItemClassification@Item@GAME@@UEBA?AW4ItemClassification@2@_N@Z", 0, true, false, (void**)&g_api.getItemClassification},
    {"Game.dll", "?GetDropClassification@Item@GAME@@QEBA?AW4ItemClassification@2@XZ", 0, true, false, (void**)&g_api.getDropClassification},
    {"Game.dll", "?GetPrefixClassification@Item@GAME@@QEBA?AW4ItemClassification@2@XZ", 0, true, false, (void**)&g_api.getPrefixClassification},
    {"Game.dll", "?GetSuffixClassification@Item@GAME@@QEBA?AW4ItemClassification@2@XZ", 0, true, false, (void**)&g_api.getSuffixClassification},
    {"Game.dll", "?GetItemLevel@Item@GAME@@QEBAIXZ", 0, true, false, (void**)&g_api.getItemLevel},
    {"Game.dll", "?GetLevelRequirement@Item@GAME@@UEBAIXZ", 0, true, false, (void**)&g_api.getLevelRequirement},
    {"Game.dll", "?GetItemReplicaInfo@Item@GAME@@UEBAXAEAUItemReplicaInfo@2@@Z", 0, true, false, (void**)&g_api.getItemReplicaInfo},
    {"Game.dll", "?CreateItem@Item@GAME@@SAPEAV12@AEBUItemReplicaInfo@2@@Z", 0, false, false, (void**)&g_api.createItem},

    {"Game.dll", "?GetItemSetName@ItemEquipment@GAME@@QEBAAEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ", 0, false, false, (void**)&g_api.getItemSetName},
    {"Game.dll", "?HasAscendantBonus@ItemEquipment@GAME@@UEBA_NXZ", 0, false, false, (void**)&g_api.hasAscendantBonus},
    {"Game.dll", "?HasPetBonus@ItemEquipment@GAME@@UEBA_NXZ", 0, false, false, (void**)&g_api.hasPetBonus},
    {"Game.dll", "?HasMastery@ItemEquipment@GAME@@UEBA_NAEAVCharacter@2@_N@Z", 0, false, false, (void**)&g_api.hasMastery},
    {"Game.dll", "?IsRetaliationPresent@ItemEquipment@GAME@@UEBA_NXZ", 0, false, false, (void**)&g_api.isRetaliationPresent},

    // ---- Game.dll: 四大结构化属性 Accumulator
    {"Game.dll", "?GetCharAttributes@ItemEquipment@GAME@@UEBAXAEAVCharAttributeAccumulator@2@@Z", 0, true, false, (void**)&g_api.getCharAttributes},
    {"Game.dll", "?GetOffensiveDamageAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@M@Z", 0, true, false, (void**)&g_api.getOffensiveDamageAttributes},
    {"Game.dll", "?GetOffensiveModifierAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@@Z", 0, true, false, (void**)&g_api.getOffensiveModifierAttributes},
    {"Game.dll", "?GetDefenseAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@@Z", 0, true, false, (void**)&g_api.getDefenseAttributes},
    {"Game.dll", "?GetRetaliationAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@M@Z", 0, false, false, (void**)&g_api.getRetaliationAttributes},
    {"Game.dll", "?GetRetaliationModifierAttributes@ItemEquipment@GAME@@UEBAXAEAVCombatAttributeAccumulator@2@@Z", 0, false, false, (void**)&g_api.getRetaliationModifierAttributes},
    {"Game.dll", "?GetSkillAttributes@ItemEquipment@GAME@@UEBAXAEAVSkillAttributeAccumulator@2@@Z", 0, true, false, (void**)&g_api.getSkillAttributes},
    {"Game.dll", "?GetConversionAttributes@ItemEquipment@GAME@@UEBAXAEAVConversionAttributeAccumulator@2@@Z", 0, false, false, (void**)&g_api.getConversionAttributes},

    {"Game.dll", "??0CharAttributeAccumulator@GAME@@QEAA@XZ", 0, true, false, (void**)&g_api.ctorCharAcc},
    {"Game.dll", "??1CharAttributeAccumulator@GAME@@QEAA@XZ", 0, true, false, (void**)&g_api.dtorCharAcc},
    {"Game.dll", "?GetValue@CharAttributeAccumulator@GAME@@QEBAMW4CharAttributeType@2@@Z", 0, true, false, (void**)&g_api.charAccGetValue},
    {"Game.dll", "?GetModifier@CharAttributeAccumulator@GAME@@QEBAMW4CharAttributeType@2@@Z", 0, true, false, (void**)&g_api.charAccGetModifier},
    {"Game.dll", "?GetMultiplier@CharAttributeAccumulator@GAME@@QEBAMW4CharAttributeType@2@@Z", 0, false, false, (void**)&g_api.charAccGetMultiplier},

    {"Game.dll", "??0CombatAttributeAccumulator@GAME@@QEAA@XZ", 0, true, false, (void**)&g_api.ctorCombatAcc},
    {"Game.dll", "??1CombatAttributeAccumulator@GAME@@UEAA@XZ", 0, true, false, (void**)&g_api.dtorCombatAcc},
    {"Game.dll", "?GetTotalDamageModifierType@CombatAttributeAccumulator@GAME@@QEAAMPEAVCharacter@2@W4CombatAttributeType@2@W4DamageType@CombatAttribute@2@@Z", 0, true, false, (void**)&g_api.combatAccGetTotalDamageMod},
    {"Game.dll", "?GetTotalDurationModifierType@CombatAttributeAccumulator@GAME@@QEAAMPEAVCharacter@2@W4CombatAttributeType@2@@Z", 0, false, false, (void**)&g_api.combatAccGetTotalDurMod},
    {"Game.dll", "?GetMinMaxDamage@CombatAttributeAccumulator@GAME@@QEBAXAEAM0W4CombatAttributeType@2@MW4DamageType@CombatAttribute@2@@Z", 0, true, false, (void**)&g_api.combatAccGetMinMaxDamage},
    {"Game.dll", "?GetTotalDefenseType@CombatAttributeAccumulator@GAME@@QEAAMW4CombatAttributeType@2@@Z", 0, true, false, (void**)&g_api.combatAccGetTotalDefense},
    {"Game.dll", "?GetTotalDefenseModifierType@CombatAttributeAccumulator@GAME@@QEAAMW4CombatAttributeType@2@@Z", 0, true, false, (void**)&g_api.combatAccGetTotalDefenseMod},
    {"Game.dll", "?GetDefense@CombatAttributeAccumulator@GAME@@QEBAAEBV?$vector@PEAVCombatAttribute@GAME@@@mem@@XZ", 0, false, false, (void**)&g_api.combatAccGetDefenseVec},
    {"Game.dll", "?GetDefenseMod@CombatAttributeAccumulator@GAME@@QEBAAEBV?$vector@PEAVCombatAttribute@GAME@@@mem@@XZ", 0, false, false, (void**)&g_api.combatAccGetDefenseModVec},
    {"Game.dll", "??_7CombatAttributeDefenseCap@GAME@@6B@", 0, false, true, (void**)&g_api.vtableDefenseCap},

    {"Game.dll", "??0SkillAttributeAccumulator@GAME@@QEAA@XZ", 0, true, false, (void**)&g_api.ctorSkillAcc},
    {"Game.dll", "??1SkillAttributeAccumulator@GAME@@UEAA@XZ", 0, true, false, (void**)&g_api.dtorSkillAcc},
    {"Game.dll", "?GetValue@SkillAttributeAccumulator@GAME@@QEBAMW4SkillAttributeType@2@_N@Z", 0, true, false, (void**)&g_api.skillAccGetValue},

    {"Game.dll", "??0ConversionAttributeAccumulator@GAME@@QEAA@XZ", 0, false, false, (void**)&g_api.ctorConvAcc},
    {"Game.dll", "??1ConversionAttributeAccumulator@GAME@@QEAA@XZ", 0, false, false, (void**)&g_api.dtorConvAcc},

    {"Game.dll", "?GetShieldBlockChance@WeaponArmor_Shield@GAME@@QEBAMXZ", 0, false, false, (void**)&g_api.getShieldBlockChance},
    {"Game.dll", "?GetShieldDefense@WeaponArmor_Shield@GAME@@QEBAMXZ", 0, false, false, (void**)&g_api.getShieldDefense},
    {"Game.dll", "?GetShieldAbsorption@WeaponArmor_Shield@GAME@@QEBAMXZ", 0, false, false, (void**)&g_api.getShieldAbsorption},
    {"Game.dll", "?GetShieldRecoveryTime@WeaponArmor_Shield@GAME@@QEBAHXZ", 0, false, false, (void**)&g_api.getShieldRecoveryTime},

    {"Game.dll", "?classInfo@ItemEquipment@GAME@@1VRTTI_ClassInfo@2@B", 0, true, true, (void**)&g_api.rttiItemEquipment},
    {"Game.dll", "?classInfo@Weapon@GAME@@1VRTTI_ClassInfo@2@B", 0, false, true, (void**)&g_api.rttiWeapon},
    {"Game.dll", "?classInfo@WeaponArmor_Shield@GAME@@1VRTTI_ClassInfo@2@B", 0, false, true, (void**)&g_api.rttiWeaponArmorShield},

    // ---- Engine.dll
    {"Engine.dll", "?gEngine@GAME@@3PEAVEngine@1@EA", 0, true, true, (void**)&g_api.gEngine},
    {"Engine.dll", "?GetGraphicsEngine@Engine@GAME@@QEBAPEAVGraphicsEngine@2@XZ", 0, true, false, (void**)&g_api.getGraphicsEngine},
    {"Engine.dll", "?GetUIScaleFactor@GraphicsEngine@GAME@@QEBAMXZ", 0, true, false, (void**)&g_api.getUIScaleFactor},
    {"Engine.dll", "?LoadTexture@GraphicsEngine@GAME@@QEAAPEBVGraphicsTexture@2@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z", 0, true, false, (void**)&g_api.loadTexture},
    {"Engine.dll", "?GetTexture@GraphicsTexture@GAME@@QEBAPEBVRenderTexture@2@XZ", 0, true, false, (void**)&g_api.getTexture},
    {"Engine.dll", "?RenderRect@GraphicsCanvas@GAME@@QEAAXAEBVRect@2@0PEBVRenderTexture@2@AEBVColor@2@@Z", 0, false, false, (void**)&g_api.renderRect},
    {"Engine.dll", "?RenderStyledRect@GraphicsCanvas@GAME@@QEAAXAEBVRect@2@0PEBVRenderTexture@2@AEBVName@2@AEBVColor@2@M@Z", 0, false, false, (void**)&g_api.renderStyledRect},

    {"Engine.dll", "?GetObjectId@Object@GAME@@QEBAIXZ", 0, true, false, (void**)&g_api.getObjectId},
    {"Engine.dll", "?Get@?$Singleton@VObjectManager@GAME@@@GAME@@SAPEAVObjectManager@2@XZ", 0, true, false, (void**)&g_api.getObjectManager},
    {"Engine.dll", "?CreateObjectFromFile@ObjectManager@GAME@@QEAAPEAVObject@2@AEBV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@I_N@Z", 0, true, false, (void**)&g_api.createObjectFromFile},
    {"Engine.dll", "?DestroyObjectEx@ObjectManager@GAME@@QEAAXPEAVObject@2@PEBDH@Z", 0, true, false, (void**)&g_api.destroyObjectEx},
    {"Engine.dll", "?DestroyPendingObjects@ObjectManager@GAME@@QEAAXI@Z", 0, false, false, (void**)&g_api.destroyPendingObjects},
    {"Engine.dll", "?GetNumDeletedObjects@ObjectManager@GAME@@QEBAIXZ", 0, false, false, (void**)&g_api.getNumDeletedObjects},
    {"Engine.dll", "?SetVisibility@Entity@GAME@@UEAAX_N@Z", 0, true, false, (void**)&g_api.setVisibility},
    {"Engine.dll", "?empty@Names@GAME@@2VName@2@B", 0, true, true, (void**)&g_api.emptyName},
    {"Engine.dll", "?GetCoords@Entity@GAME@@QEBA?AVWorldCoords@2@XZ", 0, false, false, (void**)&g_api.getCoords},
    {"Engine.dll", "?StartEmitting@EffectEntity@GAME@@QEAAXXZ", 0, false, false, (void**)&g_api.startEmitting},
    {"Engine.dll", "?classInfo@EffectEntity@GAME@@1VRTTI_ClassInfo@2@B", 0, false, true, (void**)&g_api.rttiEffectEntity},
};

bool checkModuleFingerprint(const vm::TargetGameModule& km) {
    HMODULE mod = GetModuleHandleA(km.name);
    if (!mod) {
        logf("[preflight] 缺少模块: %s", km.name);
        return false;
    }
    wchar_t path[MAX_PATH * 2] = {};
    const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) return false;

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return false;
    const uint64_t actualSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        reinterpret_cast<const uint8_t*>(mod) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const uint32_t actualTs = nt->FileHeader.TimeDateStamp;

    if (actualSize != km.fileSize || actualTs != km.peTimestamp) {
        logf("[preflight] 版本指纹不匹配 %s: 期望 size=%llu ts=0x%08X，实际 size=%llu ts=0x%08X",
             km.name,
             static_cast<unsigned long long>(km.fileSize), km.peTimestamp,
             static_cast<unsigned long long>(actualSize), actualTs);
        return false;
    }
    return true;
}

}  // namespace

Api& api() { return g_api; }

const SymDef* symbolTable(size_t* outCount) {
    if (outCount) *outCount = sizeof(kSymbols) / sizeof(kSymbols[0]);
    return kSymbols;
}

bool preflight() {
    for (const auto& km : vm::kTargetGameModules) {
        if (!checkModuleFingerprint(km)) return false;
    }
    logf("[preflight] 模块指纹校验通过（Grim Dawn %s %s）", vm::kTargetGameVersion, vm::kTargetGameArch);
    return true;
}

bool resolveSymbols() {
    bool ok = true;
    size_t resolved = 0;
    const size_t total = sizeof(kSymbols) / sizeof(kSymbols[0]);
    for (size_t i = 0; i < total; ++i) {
        const auto& s = kSymbols[i];
        HMODULE mod = GetModuleHandleA(s.module);
        void* addr = mod ? reinterpret_cast<void*>(GetProcAddress(mod, s.mangled)) : nullptr;
        *s.target = addr;
        if (addr) {
            ++resolved;
        } else if (s.required) {
            logf("[symbols] 缺少必需导出 %s!%s", s.module, s.mangled);
            ok = false;
        } else {
            logf("[symbols] 可选导出缺失（已降级） %s!%s", s.module, s.mangled);
        }
    }
    logf("[symbols] 符号解析完成: %zu/%zu", resolved, total);
    return ok;
}

}  // namespace game
}  // namespace gdsf
