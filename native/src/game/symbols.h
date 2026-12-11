#pragma once
// 游戏导出函数指针表与预检入口（严禁硬编码非零 RVA）

#include <cstdint>
#include "game/abi.h"

namespace gdsf {
namespace game {

struct Api {
    // ---- GameEngine / Player
    void**  gGameEngine = nullptr;
    void    (*update)(void* engine, int dtMs) = nullptr;
    void*   (*getMainPlayer)(const void* engine) = nullptr;
    bool    (*isHardcore)(const void* player) = nullptr;
    void    (*setLootFilterDefaults)(void* player) = nullptr;
    int32_t (*getPlayerCharacterClass)(const void* player) = nullptr;
    const void* (*getSkillManager)(const void* character) = nullptr;
    uint32_t (*getNumMasteryPoints)(const void* skillManager) = nullptr;

    // ---- Item 核心 Hook 与查询
    bool     (*passLootFilter)(const void* item, int ignoreMode) = nullptr;
    void     (*createBeamLoop)(void* item) = nullptr;
    void     (*createBeamEnd)(void* item) = nullptr;
    void     (*toggleLootBeam)(void* item, bool show) = nullptr;
    void     (*appendDetailMapData)(void* item, void* outMinimapVec) = nullptr;
    void     (*onPickup)(void* item, void* character) = nullptr;
    void     (*playDropSound)(void* item) = nullptr;

    int32_t  (*getItemClassification)(const void* item, bool includeAffixes) = nullptr;
    int32_t  (*getDropClassification)(const void* item) = nullptr;
    int32_t  (*getPrefixClassification)(const void* item) = nullptr;
    int32_t  (*getSuffixClassification)(const void* item) = nullptr;
    uint32_t (*getItemLevel)(const void* item) = nullptr;
    uint32_t (*getLevelRequirement)(const void* item) = nullptr;
    void     (*getItemReplicaInfo)(const void* item, ItemReplicaInfo* outReplica) = nullptr;
    void*    (*createItem)(const ItemReplicaInfo* replica) = nullptr;

    const MsvcString* (*getItemSetName)(const void* itemEquip) = nullptr;
    bool     (*hasAscendantBonus)(const void* itemEquip) = nullptr;
    bool     (*hasPetBonus)(const void* itemEquip) = nullptr;
    bool     (*hasMastery)(const void* itemEquip, void* character, bool ownMastery) = nullptr;
    bool     (*isRetaliationPresent)(const void* itemEquip) = nullptr;

    // ---- 结构化属性 Accumulator 接口
    void  (*getCharAttributes)(const void* itemEquip, void* charAcc) = nullptr;
    void  (*getOffensiveDamageAttributes)(const void* itemEquip, void* combatAcc, float scale) = nullptr;
    void  (*getOffensiveModifierAttributes)(const void* itemEquip, void* combatAcc) = nullptr;
    void  (*getDefenseAttributes)(const void* itemEquip, void* combatAcc) = nullptr;
    void  (*getRetaliationAttributes)(const void* itemEquip, void* combatAcc, float scale) = nullptr;
    void  (*getRetaliationModifierAttributes)(const void* itemEquip, void* combatAcc) = nullptr;
    void  (*getSkillAttributes)(const void* itemEquip, void* skillAcc) = nullptr;
    void  (*getConversionAttributes)(const void* itemEquip, void* convAcc) = nullptr;

    void* (*ctorCharAcc)(void* self) = nullptr;
    void  (*dtorCharAcc)(void* self) = nullptr;
    float (*charAccGetValue)(const void* self, int attrType) = nullptr;
    float (*charAccGetModifier)(const void* self, int attrType) = nullptr;
    float (*charAccGetMultiplier)(const void* self, int attrType) = nullptr;

    void* (*ctorCombatAcc)(void* self) = nullptr;
    void  (*dtorCombatAcc)(void* self) = nullptr;
    float (*combatAccGetTotalDamageMod)(void* self, void* character, int combatType, int dmgType) = nullptr;
    float (*combatAccGetTotalDurMod)(void* self, void* character, int combatType) = nullptr;
    void  (*combatAccGetMinMaxDamage)(const void* self, float* outMin, float* outMax, int combatType, float scale, int dmgType) = nullptr;
    float (*combatAccGetTotalDefense)(void* self, int combatType) = nullptr;
    float (*combatAccGetTotalDefenseMod)(void* self, int combatType) = nullptr;
    const void* (*combatAccGetDefenseVec)(const void* self) = nullptr;
    const void* (*combatAccGetDefenseModVec)(const void* self) = nullptr;
    const void* vtableDefenseCap = nullptr;

    void* (*ctorSkillAcc)(void* self) = nullptr;
    void  (*dtorSkillAcc)(void* self) = nullptr;
    float (*skillAccGetValue)(const void* self, int skillAttrType, bool isMod) = nullptr;

    void* (*ctorConvAcc)(void* self) = nullptr;
    void  (*dtorConvAcc)(void* self) = nullptr;

    float (*getShieldBlockChance)(const void* shield) = nullptr;
    float (*getShieldDefense)(const void* shield) = nullptr;
    float (*getShieldAbsorption)(const void* shield) = nullptr;
    int   (*getShieldRecoveryTime)(const void* shield) = nullptr;

    const void* rttiItemEquipment = nullptr;
    const void* rttiWeapon = nullptr;
    const void* rttiWeaponArmorShield = nullptr;

    // ---- Engine.dll
    void**      gEngine = nullptr;
    void*       (*getGraphicsEngine)(const void* engine) = nullptr;
    float       (*getUIScaleFactor)(const void* gfxEngine) = nullptr;
    const void* (*loadTexture)(void* gfxEngine, const MsvcString* path) = nullptr;
    const void* (*getTexture)(const void* gfxTex) = nullptr;
    void        (*renderRect)(void* canvas, const GameRect* dst, const GameRect* src, const void* renderTex, const GameColor* color) = nullptr;
    void        (*renderStyledRect)(void* canvas, const GameRect* dst, const GameRect* src, const void* renderTex, const void* name, const GameColor* color, float f) = nullptr;

    uint32_t    (*getObjectId)(const void* obj) = nullptr;
    void*       (*getObjectManager)() = nullptr;
    void*       (*createObjectFromFile)(void* om, const MsvcString* record, uint32_t objId, bool preload) = nullptr;
    void        (*destroyObjectEx)(void* om, void* obj, const char* file, int line) = nullptr;
    void        (*destroyPendingObjects)(void* om, uint32_t maxCount) = nullptr;
    uint32_t    (*getNumDeletedObjects)(const void* om) = nullptr;
    void        (*setVisibility)(void* entity, bool visible) = nullptr;
    const void* emptyName = nullptr;
    void*       (*getCoords)(const void* entity, void* outWorldCoords) = nullptr;
    void        (*startEmitting)(void* effectEntity) = nullptr;
    const void* rttiEffectEntity = nullptr;
};

struct SymDef {
    const char* module;
    const char* mangled;
    uint32_t    rva;       // 必须为 0（禁止硬编码 RVA 回退）
    bool        required;
    bool        isData;
    void**      target;
};

Api& api();
const SymDef* symbolTable(size_t* outCount);

// 预检（核对模块文件大小与 PE TimeDateStamp + 全部必需导出）
bool preflight();
bool resolveSymbols();

}  // namespace game
}  // namespace gdsf
