#include "game/game_enum_bridge.h"

namespace gdsf {
namespace game {

namespace {
const GameEnumBridgeTable* g_overrideBridge = nullptr;
}  // namespace

GameEnumBridgeTable makeGrimDawnV1312Bridge() {
    GameEnumBridgeTable t{};
    t.gameClassToGdsf.fill(-1);
    t.gameItemTypeToGdsf.fill(-1);
    t.gameWeaponTypeToGdsf.fill(-1);
    t.gdsfQualityToGameClass.fill(-1);
    t.gdsfCharAttrToGame.fill(-1);
    t.gdsfCombatAttrToGame.fill(-1);
    t.gdsfDamageTypeToGame.fill(-1);
    t.gdsfSkillAttrToGame.fill(-1);

    // ---- 1. ItemClassification (Game.dll v1.3.1.2 GetStringAsEnum<ItemClassification> 实证) ----
    // 双向映射：若未来版本游戏改号（如 Legendary 改为 3），仅修改此处，所有历史规则零改动生效。
    auto bindQuality = [&](int32_t gdsfId, int32_t gameId) {
        if (gameId >= 0 && static_cast<size_t>(gameId) < t.gameClassToGdsf.size())
            t.gameClassToGdsf[static_cast<size_t>(gameId)] = gdsfId;
        if (gdsfId >= 0 && static_cast<size_t>(gdsfId) < t.gdsfQualityToGameClass.size())
            t.gdsfQualityToGameClass[static_cast<size_t>(gdsfId)] = gameId;
    };
    bindQuality(gdsf_quality::kCommon,       0);
    bindQuality(gdsf_quality::kMagical,      1);
    bindQuality(gdsf_quality::kRare,         2);
    bindQuality(gdsf_quality::kEpic,         3);
    bindQuality(gdsf_quality::kLegendary,    4);
    bindQuality(gdsf_quality::kDoubleRare,   16);
    bindQuality(gdsf_quality::kMiDoubleRare, 17);

    t.gameClassMagical      = 1;
    t.gameClassRare         = 2;
    t.gameClassBroken       = 5;
    t.gameClassDoubleRare   = 16;
    t.gameClassMiDoubleRare = 17;

    // ---- 2. Item_Type (仅装备部位，Game.dll v1.3.1.2 实证) ----
    static constexpr int32_t kEquipItemTypes[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 13, 14, 15};
    for (int32_t id : kEquipItemTypes) {
        t.gameItemTypeToGdsf[static_cast<size_t>(id)] = id;
    }

    // ---- 3. Weapon_Type (Game.dll v1.3.1.2 实证) ----
    static constexpr int32_t kWeaponTypes[] = {2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 15, 16, 17, 18};
    for (int32_t id : kWeaponTypes) {
        t.gameWeaponTypeToGdsf[static_cast<size_t>(id)] = id;
    }

    // ---- 4. CharAttributeType (Game.dll v1.3.1.2 实证 1..57) ----
    for (int32_t id = 1; id <= 57; ++id) {
        t.gdsfCharAttrToGame[static_cast<size_t>(id)] = id;
    }

    // ---- 5. CombatAttributeType (Game.dll v1.3.1.2 实证 0..64) ----
    for (int32_t id = 0; id <= 64; ++id) {
        t.gdsfCombatAttrToGame[static_cast<size_t>(id)] = id;
    }

    // ---- 6. CombatAttribute::DamageType (Game.dll v1.3.1.2 实证 0=None, 1=Abs, 2=Dur) ----
    t.gdsfDamageTypeToGame[0] = 0;
    t.gdsfDamageTypeToGame[1] = 1;
    t.gdsfDamageTypeToGame[2] = 2;

    // ---- 7. SkillAttributeType (Game.dll v1.3.1.2 实证 1..4) ----
    for (int32_t id = 1; id <= 4; ++id) {
        t.gdsfSkillAttrToGame[static_cast<size_t>(id)] = id;
    }

    return t;
}

const GameEnumBridgeTable& activeEnumBridge() {
    if (g_overrideBridge) return *g_overrideBridge;
    static const GameEnumBridgeTable kDefault = makeGrimDawnV1312Bridge();
    return kDefault;
}

void setActiveEnumBridgeForTest(const GameEnumBridgeTable* customOrNullForDefault) {
    g_overrideBridge = customOrNullForDefault;
}

}  // namespace game
}  // namespace gdsf
