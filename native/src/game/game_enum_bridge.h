#pragma once
// Grim Dawn 游戏枚举双向桥接层（严格归属 native/src/game/ 适配层，与 native/src/vm/ 完全解耦）
//
// 职责：
// 1. 将游戏内 Game.dll 原始枚举值（ItemClassification / Item_Type / Weapon_Type）翻译为
//    永久冻结的 GDSF 规范枚举值（Canonical ID），保证历史 .gdsf 与已编译 .sfbin 跨版本零失效；
// 2. 将 VM 传入的 GDSF 规范属性/枚举 ID（CharAttribute / CombatAttribute / DamageType /
//    SkillAttribute / Quality）翻译为当前目标版本 Game.dll 真实的内部枚举值；
// 3. 未来适配新版本 Grim Dawn 时，严禁修改 VM 层与 runtime_schema.cpp 中已冻结的规范 ID，
//    只需在本桥接层更新对应映射表即可。

#include <array>
#include <cstdint>

namespace gdsf {
namespace game {

// 永久冻结的 GDSF 规范品质枚举（与 runtime_schema.cpp 中 enums.quality 一致，严禁随游戏改号）
namespace gdsf_quality {
constexpr int32_t kCommon        = 0;
constexpr int32_t kMagical       = 1;
constexpr int32_t kRare          = 2;
constexpr int32_t kEpic          = 3;
constexpr int32_t kLegendary     = 4;
constexpr int32_t kDoubleRare    = 16;
constexpr int32_t kMiDoubleRare  = 17;
}  // namespace gdsf_quality

// 永久冻结的 GDSF 规范战斗聚合类型 ID（供 item_inspector.cpp 做等效合成时引用）
namespace gdsf_combat {
constexpr uint8_t kPhysical     = 2;
constexpr uint8_t kPierce       = 4;
constexpr uint8_t kCold         = 5;
constexpr uint8_t kFire         = 6;
constexpr uint8_t kPoison       = 7;
constexpr uint8_t kLightning    = 8;
constexpr uint8_t kVitality     = 9;
constexpr uint8_t kChaos        = 10;
constexpr uint8_t kAether       = 11;
constexpr uint8_t kBleeding     = 15;
constexpr uint8_t kElemental    = 58;
constexpr uint8_t kCritDamage   = 59;
constexpr uint8_t kAll          = 60;
constexpr uint8_t kAllMaxResist = 64;
}  // namespace gdsf_combat

struct GameEnumBridgeTable {
    static constexpr size_t kMaxClassEntries      = 32;
    static constexpr size_t kMaxItemTypeEntries   = 32;
    static constexpr size_t kMaxWeaponTypeEntries = 32;
    static constexpr size_t kMaxCharEntries       = 64;
    static constexpr size_t kMaxCombatEntries     = 80;
    static constexpr size_t kMaxDmgTypeEntries    = 8;
    static constexpr size_t kMaxSkillEntries      = 16;

    // 出站查表：Game.dll 原始枚举 -> GDSF 规范枚举（-1 表示未映射）
    std::array<int32_t, kMaxClassEntries>      gameClassToGdsf{};
    std::array<int32_t, kMaxItemTypeEntries>   gameItemTypeToGdsf{};
    std::array<int32_t, kMaxWeaponTypeEntries> gameWeaponTypeToGdsf{};

    // 入站查表：GDSF 规范枚举 -> Game.dll 原始枚举（-1 表示未映射）
    std::array<int32_t, kMaxClassEntries>      gdsfQualityToGameClass{};
    std::array<int32_t, kMaxCharEntries>       gdsfCharAttrToGame{};
    std::array<int32_t, kMaxCombatEntries>     gdsfCombatAttrToGame{};
    std::array<int32_t, kMaxDmgTypeEntries>    gdsfDamageTypeToGame{};
    std::array<int32_t, kMaxSkillEntries>      gdsfSkillAttrToGame{};

    // Game.dll 内部用于 Hook / Flag / 光柱覆写的原始 ItemClassification 常量
    int32_t gameClassMagical      = 1;
    int32_t gameClassRare         = 2;
    int32_t gameClassBroken       = 5;
    int32_t gameClassDoubleRare   = 16;
    int32_t gameClassMiDoubleRare = 17;
};

// 构造 Grim Dawn v1.3.1.2 (x64) 实证桥接表
GameEnumBridgeTable makeGrimDawnV1312Bridge();

// 获取当前激活的桥接表
const GameEnumBridgeTable& activeEnumBridge();

// 供离线单元测试注入模拟重排后的游戏枚举表（验证零改规则即可免疫游戏枚举漂移）
void setActiveEnumBridgeForTest(const GameEnumBridgeTable* customOrNullForDefault);

// ---- 便捷静态内联翻译函数 ----

inline int32_t gameClassToGdsf(int32_t gameRaw, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gameRaw >= 0 && static_cast<size_t>(gameRaw) < b.gameClassToGdsf.size()) {
        const int32_t mapped = b.gameClassToGdsf[static_cast<size_t>(gameRaw)];
        if (mapped >= 0) return mapped;
    }
    return gameRaw;
}

inline int32_t gdsfQualityToGameClass(int32_t gdsfQuality, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gdsfQuality >= 0 && static_cast<size_t>(gdsfQuality) < b.gdsfQualityToGameClass.size()) {
        return b.gdsfQualityToGameClass[static_cast<size_t>(gdsfQuality)];
    }
    return -1;
}

inline int32_t gameItemTypeToGdsf(int32_t gameRaw, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gameRaw >= 0 && static_cast<size_t>(gameRaw) < b.gameItemTypeToGdsf.size()) {
        const int32_t mapped = b.gameItemTypeToGdsf[static_cast<size_t>(gameRaw)];
        if (mapped >= 0) return mapped;
    }
    return gameRaw;
}

inline int32_t gameWeaponTypeToGdsf(int32_t gameRaw, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gameRaw >= 0 && static_cast<size_t>(gameRaw) < b.gameWeaponTypeToGdsf.size()) {
        const int32_t mapped = b.gameWeaponTypeToGdsf[static_cast<size_t>(gameRaw)];
        if (mapped >= 0) return mapped;
    }
    return gameRaw;
}

inline int32_t gdsfCharAttrToGame(uint8_t gdsfAttr, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gdsfAttr < b.gdsfCharAttrToGame.size()) {
        return b.gdsfCharAttrToGame[gdsfAttr];
    }
    return -1;
}

inline int32_t gdsfCombatAttrToGame(uint8_t gdsfCombat, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gdsfCombat < b.gdsfCombatAttrToGame.size()) {
        return b.gdsfCombatAttrToGame[gdsfCombat];
    }
    return -1;
}

inline int32_t gdsfDamageTypeToGame(uint8_t gdsfDmgType, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gdsfDmgType < b.gdsfDamageTypeToGame.size()) {
        return b.gdsfDamageTypeToGame[gdsfDmgType];
    }
    return -1;
}

inline int32_t gdsfSkillAttrToGame(uint8_t gdsfSkill, const GameEnumBridgeTable& b = activeEnumBridge()) {
    if (gdsfSkill < b.gdsfSkillAttrToGame.size()) {
        return b.gdsfSkillAttrToGame[gdsfSkill];
    }
    return -1;
}

}  // namespace game
}  // namespace gdsf
