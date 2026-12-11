#pragma once
// 无循环栈式规则字节码虚拟机（纯 C++17，零堆分配，必然终止）

#include <cstdint>
#include <string_view>

#include "gdsf_ext_abi.h"
#include "vm/ext_registry.h"
#include "vm/sfbin_format.h"
#include "vm/verifier.h"

namespace gdsf {
namespace vm {

// 装备只读数据源接口：游戏内由 GameItemInspector 实现，离线测试由 MockItemDataSource 实现
class IItemDataSource {
public:
    virtual ~IItemDataSource() = default;

    virtual int32_t getClassification() = 0;
    virtual int32_t getDropClassification() = 0;
    virtual int32_t getItemType() = 0;
    virtual int32_t getWeaponType() = 0;
    virtual int32_t getItemLevel() = 0;
    virtual int32_t getReqLevel() = 0;
    virtual bool    hasFlag(ItemFlag flag) = 0;

    // 返回已规范化（小写 + '/'）的 DBR 记录路径（空串表示无）
    virtual std::string_view getRecordPath(RecordKind kind) = 0;

    // 结构化数值读取（由实现方按需惰性初始化游戏 Accumulator）
    virtual float getCharStat(uint8_t attrType, uint8_t mode) = 0;
    virtual float getCombatStat(CombatDomain domain, uint8_t combatType, uint8_t dmgType) = 0;
    virtual float getSkillStat(uint8_t skillAttrType, uint8_t isMod) = 0;
    virtual float getShieldStat(uint8_t field) = 0;

    // 宠物加成 / 伤害转化 / 技能与专精等级加成
    virtual float getPetCharStat(uint8_t attrType, uint8_t mode) { (void)attrType; (void)mode; return 0.0f; }
    virtual float getPetCombatStat(CombatDomain domain, uint8_t combatType, uint8_t dmgType) {
        (void)domain; (void)combatType; (void)dmgType; return 0.0f;
    }
    virtual float getConversion(uint8_t scope, uint8_t fromType, uint8_t toType) {
        (void)scope; (void)fromType; (void)toType; return 0.0f;
    }
    // 种族歧视伤害加成%（raceId: 0=任意种族最大值, 1=Race001亡灵..12=Race012野兽）
    virtual float getRacialDamage(uint8_t raceId) {
        (void)raceId; return 0.0f;
    }
    virtual int32_t getAllSkillAugment() { return 0; }
    virtual int32_t getSkillAugmentForSet(SkillAugmentMode mode, const CompiledProgram& prog, uint16_t setIdx) {
        (void)mode; (void)prog; (void)setIdx; return 0;
    }

    // 填充传给外部 Provider 的轻量只读视图
    virtual void fillItemView(GdsfItemViewV1& outView) = 0;

    // 可选：外部集合元素的自定义虚拟 Map 属性覆盖（默认返回 false，回落至全局 PropTable）
    virtual bool tryReadDynamicProp(uint64_t keyHash, GdsfExtValue& outVal) {
        (void)keyHash; (void)outVal; return false;
    }
};

struct VmValue {
    GdsfExtValType tag = GDSF_VAL_UNKNOWN;
    union {
        double      num;
        int32_t     i32;
        float       f32;
        uint8_t     b;
        const char* str;
    };

    static VmValue makeUnknown() {
        VmValue v;
        v.tag = GDSF_VAL_UNKNOWN;
        v.num = 0.0;
        return v;
    }
    static VmValue makeBool(bool x) {
        VmValue v;
        v.tag = GDSF_VAL_BOOL;
        v.b = x ? 1 : 0;
        return v;
    }
    static VmValue makeNumber(double x) {
        VmValue v;
        v.tag = GDSF_VAL_FLOAT64;
        v.num = x;
        return v;
    }
    static VmValue makeI32(int32_t x) {
        return makeNumber(static_cast<double>(x));
    }
    static VmValue makeF32(float x) {
        return makeNumber(static_cast<double>(x));
    }
    static VmValue makeStr(const char* s) {
        VmValue v;
        v.tag = GDSF_VAL_STRING;
        v.str = s ? s : "";
        return v;
    }
};

struct VmExecStats {
    uint32_t instructionsExecuted = 0;
    uint32_t statReads = 0;
};

// 外部仓库装备 Replica 物化求值抽象接口（纯 C++17 依赖反转：由游戏层实现并带缓存，VM 层保持零游戏依赖）
class IReplicaEvaluator {
public:
    using SourceCallback = void (*)(IItemDataSource& src, void* cbCtx);
    virtual ~IReplicaEvaluator() = default;
    // 返回 true 表示成功提供只读 IItemDataSource 并已调用 cb；返回 false 表示当前无法物化（如未进世界）
    virtual bool withReplicaSource(const GdsfItemReplicaV1& replica, SourceCallback cb, void* cbCtx) = 0;
};

// 执行已通过 Verifier 校验的字节码程序
FilterDecision executeProgram(
    const CompiledProgram& program,
    const ResolvedExtTable* extTable,
    IItemDataSource& item,
    VmExecStats* outStats = nullptr,
    IReplicaEvaluator* replicaEvaluator = nullptr);

}  // namespace vm
}  // namespace gdsf
