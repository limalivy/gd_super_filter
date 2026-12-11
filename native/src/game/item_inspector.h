#pragma once
// 游戏实时 GAME::Item* 只读数据采集器（实现 vm::IItemDataSource）
// 所有昂贵字段（ItemReplicaInfo、角色/宠物/转化 Accumulator）均按需惰性构造并在析构时安全释放。

#include <string>

#include "game/abi.h"
#include "vm/vm.h"

namespace gdsf {
namespace game {

class GameItemInspector final : public vm::IItemDataSource {
public:
    GameItemInspector(const void* item, void* player);
    ~GameItemInspector() override;

    int32_t getClassification() override;
    int32_t getDropClassification() override;
    int32_t getItemType() override;
    int32_t getWeaponType() override;
    int32_t getItemLevel() override;
    int32_t getReqLevel() override;
    bool    hasFlag(vm::ItemFlag flag) override;

    std::string_view getRecordPath(vm::RecordKind kind) override;

    float getCharStat(uint8_t attrType, uint8_t mode) override;
    float getCombatStat(vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType) override;
    float getSkillStat(uint8_t skillAttrType, uint8_t isMod) override;
    float getShieldStat(uint8_t field) override;

    float   getPetCharStat(uint8_t attrType, uint8_t mode) override;
    float   getPetCombatStat(vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType) override;
    float   getConversion(uint8_t scope, uint8_t fromType, uint8_t toType) override;
    float   getRacialDamage(uint8_t raceId) override;
    int32_t getAllSkillAugment() override;
    int32_t getSkillAugmentForSet(vm::SkillAugmentMode mode, const vm::CompiledProgram& prog, uint16_t setIdx) override;

    void fillItemView(GdsfItemViewV1& outView) override;

private:
    void ensureReplica();
    void ensureCharAcc();
    void ensureCombatAcc(int slotIdx);  // 0=offDmg, 1=offMod, 2=def, 3=retalDmg, 4=retalMod
    void ensureSkillAcc();
    void ensureConvAcc();

    void ensurePetCharAcc();
    void ensurePetCombatAcc(int slotIdx);
    void ensurePetConvAcc();

    float readCombatFromAcc(bool isPet, vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType);
    static float readDefenseCap(const void* combatAccPtr, uint8_t combatType);
    static float readDefenseDur(const void* combatAccPtr, uint8_t combatType);
    static float readConversionSum(const void* convAccPtr, uint8_t fromType, uint8_t toType);

    const void* item_ = nullptr;
    void*       player_ = nullptr;
    bool        isEquip_ = false;
    bool        isWeapon_ = false;
    bool        isShield_ = false;

    bool replicaLoaded_ = false;
    std::string normRecords_[5];

    bool charAccReady_ = false;
    CharAttrAccumBuf charAcc_{};

    bool combatAccReady_[5] = {};
    CombatAttrAccumBuf combatAcc_[5]{};

    bool skillAccReady_ = false;
    SkillAttrAccumBuf skillAcc_{};

    bool convAccReady_ = false;
    ConvAttrAccumBuf convAcc_{};

    bool petCharAccReady_ = false;
    CharAttrAccumBuf petCharAcc_{};

    bool petCombatAccReady_[5] = {};
    CombatAttrAccumBuf petCombatAcc_[5]{};

    bool petConvAccReady_ = false;
    ConvAttrAccumBuf petConvAcc_{};
};

}  // namespace game
}  // namespace gdsf
