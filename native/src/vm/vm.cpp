#include "vm/vm.h"
#include "vm/prop_table.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace gdsf {
namespace vm {
namespace {

bool asNumber(const VmValue& v, double& out) {
    if (v.tag == GDSF_VAL_FLOAT64) {
        if (!std::isfinite(v.num)) return false;
        out = v.num;
        return true;
    }
    if (v.tag == GDSF_VAL_FLOAT32) {
        if (!std::isfinite(v.f32)) return false;
        out = static_cast<double>(v.f32);
        return true;
    }
    if (v.tag == GDSF_VAL_INT32) {
        out = static_cast<double>(v.i32);
        return true;
    }
    return false;
}

// 统一 double 混合容差（绝对 + 相对），与 C# RuleSimulator 逐公式一致
// 1e-12 容差可消除 0.1+0.2==0.3 等经典浮点误差，同时保证全部 32 位整数精确可区分
bool almostEqual(double a, double b) {
    const double scale = std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= 1e-12 * scale;
}

bool asTruthy(const VmValue& v) {
    switch (v.tag) {
        case GDSF_VAL_BOOL:    return v.b != 0;
        case GDSF_VAL_FLOAT64: return std::isfinite(v.num) && !almostEqual(v.num, 0.0);
        case GDSF_VAL_INT32:   return v.i32 != 0;
        case GDSF_VAL_FLOAT32: return std::isfinite(v.f32) && v.f32 != 0.0f;
        case GDSF_VAL_STRING:  return v.str && v.str[0] != '\0';
        case GDSF_VAL_UNKNOWN:
        default:               return false;  // 保守降级
    }
}

VmValue compareValues(Opcode op, const VmValue& lhs, const VmValue& rhs) {
    // Kleene 三值逻辑：任意一侧为 Unknown，比较结果保持 Unknown（避免 !Unknown 翻转为 true 误隐藏）
    if (lhs.tag == GDSF_VAL_UNKNOWN || rhs.tag == GDSF_VAL_UNKNOWN) {
        return VmValue::makeUnknown();
    }

    // 统一数值全序自洽比较
    double a = 0.0, b = 0.0;
    if (asNumber(lhs, a) && asNumber(rhs, b)) {
        const bool eq = almostEqual(a, b);
        switch (op) {
            case Opcode::CMP_EQ: return VmValue::makeBool(eq);
            case Opcode::CMP_NE: return VmValue::makeBool(!eq);
            case Opcode::CMP_GE: return VmValue::makeBool(a > b || eq);
            case Opcode::CMP_LE: return VmValue::makeBool(a < b || eq);
            case Opcode::CMP_GT: return VmValue::makeBool(a > b && !eq);
            case Opcode::CMP_LT: return VmValue::makeBool(a < b && !eq);
            default:             return VmValue::makeBool(false);
        }
    }

    // 布尔比较
    if (lhs.tag == GDSF_VAL_BOOL && rhs.tag == GDSF_VAL_BOOL) {
        if (op == Opcode::CMP_EQ) return VmValue::makeBool(lhs.b == rhs.b);
        if (op == Opcode::CMP_NE) return VmValue::makeBool(lhs.b != rhs.b);
        return VmValue::makeBool(false);
    }

    // 字符串比较
    if (lhs.tag == GDSF_VAL_STRING && rhs.tag == GDSF_VAL_STRING) {
        const int cmp = std::strcmp(lhs.str ? lhs.str : "", rhs.str ? rhs.str : "");
        if (op == Opcode::CMP_EQ) return VmValue::makeBool(cmp == 0);
        if (op == Opcode::CMP_NE) return VmValue::makeBool(cmp != 0);
        return VmValue::makeBool(false);
    }

    return VmValue::makeBool(false);
}

bool marshalExtArg(const VmValue& src, uint32_t expectedType, GdsfExtValue& dst) {
    dst.reserved = 0;
    dst.f64 = 0.0;
    if (src.tag == GDSF_VAL_UNKNOWN) {
        dst.type = GDSF_VAL_UNKNOWN;
        return false;
    }
    double num = 0.0;
    if (asNumber(src, num)) {
        if (expectedType == GDSF_VAL_INT32) {
            const double rounded = std::round(num);
            if (!std::isfinite(rounded) ||
                rounded < static_cast<double>(std::numeric_limits<int32_t>::min()) ||
                rounded > static_cast<double>(std::numeric_limits<int32_t>::max())) {
                dst.type = GDSF_VAL_UNKNOWN;
                return false;
            }
            dst.type = GDSF_VAL_INT32;
            dst.i32 = static_cast<int32_t>(rounded);
            return true;
        }
        if (expectedType == GDSF_VAL_FLOAT32) {
            constexpr double kFltMax = static_cast<double>(std::numeric_limits<float>::max());
            if (!std::isfinite(num) || std::fabs(num) > kFltMax) {
                dst.type = GDSF_VAL_UNKNOWN;
                return false;
            }
            const float f = static_cast<float>(num);
            if (!std::isfinite(f)) {
                dst.type = GDSF_VAL_UNKNOWN;
                return false;
            }
            dst.type = GDSF_VAL_FLOAT32;
            dst.f32 = f;
            return true;
        }
        dst.type = GDSF_VAL_FLOAT64;
        dst.f64 = num;
        return true;
    }
    dst.type = static_cast<uint32_t>(src.tag);
    if (src.tag == GDSF_VAL_BOOL) {
        dst.b = src.b;
        return true;
    }
    if (src.tag == GDSF_VAL_STRING) {
        dst.str = src.str;
        return true;
    }
    dst.type = GDSF_VAL_UNKNOWN;
    return false;
}

VmValue unmarshalExtValue(const GdsfExtValue& v) {
    switch (v.type) {
        case GDSF_VAL_BOOL:    return VmValue::makeBool(v.b != 0);
        case GDSF_VAL_INT32:   return VmValue::makeNumber(static_cast<double>(v.i32));
        case GDSF_VAL_FLOAT32: return std::isfinite(v.f32) ? VmValue::makeNumber(static_cast<double>(v.f32)) : VmValue::makeUnknown();
        case GDSF_VAL_FLOAT64: return std::isfinite(v.f64) ? VmValue::makeNumber(v.f64) : VmValue::makeUnknown();
        case GDSF_VAL_STRING:  return VmValue::makeStr(v.str);
        default:               return VmValue::makeUnknown();
    }
}

// 栈上轻量适配器：将外部集合元素 GdsfExtElemV1 包装为 IItemDataSource（零堆分配）
class ExtElemDataSource final : public IItemDataSource {
public:
    explicit ExtElemDataSource(const GdsfExtElemV1& elem) : elem_(elem) {}

    int32_t getClassification() override { return elem_.view ? elem_.view->classification : 0; }
    int32_t getDropClassification() override { return elem_.view ? elem_.view->dropClassification : 0; }
    int32_t getItemType() override { return elem_.view ? elem_.view->itemType : 0; }
    int32_t getWeaponType() override { return elem_.view ? elem_.view->weaponType : 0; }
    int32_t getItemLevel() override { return elem_.view ? elem_.view->itemLevel : 0; }
    int32_t getReqLevel() override { return elem_.view ? elem_.view->reqLevel : 0; }

    bool hasFlag(ItemFlag flag) override {
        if (elem_.hasFlag) {
            return elem_.hasFlag(static_cast<uint8_t>(flag), elem_.elemUserData) != 0;
        }
        if (!elem_.view) return false;
        switch (flag) {
            case ItemFlag::IS_MI:       return elem_.view->isMI != 0;
            case ItemFlag::IS_SET:      return elem_.view->isSet != 0;
            case ItemFlag::IS_ASCENDED: return elem_.view->isAscended != 0;
            default:                    return false;
        }
    }

    std::string_view getRecordPath(RecordKind kind) override {
        if (!elem_.view) return {};
        switch (kind) {
            case RecordKind::BASE:   return elem_.view->baseRecord ? elem_.view->baseRecord : "";
            case RecordKind::PREFIX: return elem_.view->prefixRecord ? elem_.view->prefixRecord : "";
            case RecordKind::SUFFIX: return elem_.view->suffixRecord ? elem_.view->suffixRecord : "";
            case RecordKind::SET:    return elem_.view->setRecord ? elem_.view->setRecord : "";
            default:                 return {};
        }
    }

    float getCharStat(uint8_t attrType, uint8_t mode) override {
        return readStatF(GDSF_ELEM_STAT_CHAR, attrType, mode, 0);
    }
    float getCombatStat(CombatDomain domain, uint8_t combatType, uint8_t dmgType) override {
        return readStatF(GDSF_ELEM_STAT_COMBAT, static_cast<uint32_t>(domain), combatType, dmgType);
    }
    float getSkillStat(uint8_t skillType, uint8_t isMod) override {
        return readStatF(GDSF_ELEM_STAT_SKILL, skillType, isMod, 0);
    }
    float getShieldStat(uint8_t field) override {
        return readStatF(GDSF_ELEM_STAT_SHIELD, field, 0, 0);
    }
    float getPetCharStat(uint8_t attrType, uint8_t mode) override {
        return readStatF(GDSF_ELEM_STAT_PET_CHAR, attrType, mode, 0);
    }
    float getPetCombatStat(CombatDomain domain, uint8_t combatType, uint8_t dmgType) override {
        return readStatF(GDSF_ELEM_STAT_PET_COMBAT, static_cast<uint32_t>(domain), combatType, dmgType);
    }
    float getConversion(uint8_t scope, uint8_t fromType, uint8_t toType) override {
        return readStatF(GDSF_ELEM_STAT_CONVERSION, scope, fromType, toType);
    }
    float getRacialDamage(uint8_t raceId) override {
        return readStatF(GDSF_ELEM_STAT_RACIAL_DMG, raceId, 0, 0);
    }
    int32_t getAllSkillAugment() override {
        return static_cast<int32_t>(std::llround(readStatD(GDSF_ELEM_STAT_ALL_SKILLS, 0, 0, 0)));
    }
    void fillItemView(GdsfItemViewV1& outView) override {
        if (elem_.view) outView = *elem_.view;
    }
    bool tryReadDynamicProp(uint64_t keyHash, GdsfExtValue& outVal) override {
        if (!elem_.readPropByHash) return false;
        return elem_.readPropByHash(keyHash, &outVal, elem_.elemUserData) == GDSF_EXT_OK;
    }

private:
    double readStatD(uint8_t kind, uint32_t a, uint32_t b, uint32_t c) const {
        if (!elem_.readStat) return 0.0;
        double v = 0.0;
        if (elem_.readStat(kind, a, b, c, &v, elem_.elemUserData) == GDSF_EXT_OK && std::isfinite(v)) {
            return v;
        }
        return 0.0;
    }
    float readStatF(uint8_t kind, uint32_t a, uint32_t b, uint32_t c) const {
        return static_cast<float>(readStatD(kind, a, b, c));
    }

    const GdsfExtElemV1& elem_;
};

// 前向声明内部切片执行器（供主规则与 Lambda 聚合子切片复用）
bool runBytecodeSlice(
    const CompiledProgram& program,
    const ResolvedExtTable* extTable,
    IItemDataSource& currentItem,
    IItemDataSource* elemItem,
    size_t startPc,
    size_t endPc,
    bool isLambda,
    FilterDecision* decision,
    VmValue* outLambdaValue,
    bool& itemViewFilled,
    GdsfItemViewV1& itemView,
    uint32_t& totalAggSteps,
    VmExecStats* stats,
    IReplicaEvaluator* replicaEvaluator);

struct AggRunContext {
    const CompiledProgram* program = nullptr;
    const ResolvedExtTable* extTable = nullptr;
    IItemDataSource* currentItem = nullptr;
    IReplicaEvaluator* replicaEvaluator = nullptr;
    LambdaSliceEntry lambda{};
    AggOp op = AggOp::ALL;
    bool* itemViewFilled = nullptr;
    GdsfItemViewV1* itemView = nullptr;
    uint32_t* totalAggSteps = nullptr;
    VmExecStats* stats = nullptr;

    uint32_t count = 0;
    bool     boolAcc = true;
    double   numAcc = 0.0;
    bool     hasNumAcc = false;
    bool     sawUnknown = false;
    bool     truncated = false;
};

struct LambdaRunRelay {
    AggRunContext* ctx = nullptr;
    VmValue* outVal = nullptr;
};

void invokeLambdaOnElemSource(IItemDataSource& elemSrc, void* cbCtx) {
    auto* relay = static_cast<LambdaRunRelay*>(cbCtx);
    if (!relay || !relay->ctx || !relay->outVal) return;
    auto* ctx = relay->ctx;
    uint32_t dummySteps = 0;
    runBytecodeSlice(
        *ctx->program,
        ctx->extTable,
        *ctx->currentItem,
        &elemSrc,
        ctx->lambda.startPc,
        ctx->lambda.endPc,
        /*isLambda=*/true,
        /*decision=*/nullptr,
        relay->outVal,
        *ctx->itemViewFilled,
        *ctx->itemView,
        ctx->totalAggSteps ? *ctx->totalAggSteps : dummySteps,
        ctx->stats,
        ctx->replicaEvaluator);
}

int32_t aggregateVisitor(const GdsfExtElemV1* elem, void* vmCtx) {
    auto* ctx = static_cast<AggRunContext*>(vmCtx);
    if (!ctx || !elem) return 0;
    // 硬上限保护：超出单次 4096 项或单次评估总预算 8192 步时标记截断，返回 Unknown（禁止把部分结果当全量）
    if (ctx->count >= kMaxAggregateItems ||
        (ctx->totalAggSteps && *ctx->totalAggSteps >= kMaxTotalAggregateSteps)) {
        ctx->truncated = true;
        return 1;
    }
    ++ctx->count;
    if (ctx->totalAggSteps) ++(*ctx->totalAggSteps);

    VmValue val = VmValue::makeUnknown();
    LambdaRunRelay relay{ctx, &val};

    const bool hasReplicaField =
        elem->structSize >= (offsetof(GdsfExtElemV1, replica) + sizeof(elem->replica)) &&
        elem->replica != nullptr &&
        elem->replica->structSize >= sizeof(GdsfItemReplicaV1);

    bool evaluatedViaReplica = false;
    if (hasReplicaField && ctx->replicaEvaluator != nullptr) {
        evaluatedViaReplica = ctx->replicaEvaluator->withReplicaSource(
            *elem->replica, &invokeLambdaOnElemSource, &relay);
    }

    if (!evaluatedViaReplica) {
        if (hasReplicaField && !elem->readStat && !elem->readPropByHash) {
            ctx->sawUnknown = true;
            return 1;
        }
        ExtElemDataSource elemSrc(*elem);
        invokeLambdaOnElemSource(elemSrc, &relay);
    }

    switch (ctx->op) {
        case AggOp::ALL:
            if (val.tag == GDSF_VAL_UNKNOWN) {
                ctx->sawUnknown = true;
                return 1;
            }
            if (!asTruthy(val)) {
                ctx->boolAcc = false;
                return 1;  // 立即短路
            }
            return 0;
        case AggOp::ANY:
            if (val.tag == GDSF_VAL_UNKNOWN) {
                ctx->sawUnknown = true;
                return 1;
            }
            if (asTruthy(val)) {
                ctx->boolAcc = true;
                return 1;  // 立即短路
            }
            return 0;
        case AggOp::COUNT:
            if (val.tag == GDSF_VAL_UNKNOWN) {
                ctx->sawUnknown = true;
                return 1;
            }
            if (asTruthy(val)) ctx->numAcc += 1.0;
            return 0;
        case AggOp::SUM: {
            double x = 0.0;
            if (!asNumber(val, x)) {
                ctx->sawUnknown = true;
                return 1;
            }
            ctx->numAcc += x;
            ctx->hasNumAcc = true;
            return 0;
        }
        case AggOp::MAX: {
            double x = 0.0;
            if (!asNumber(val, x)) {
                ctx->sawUnknown = true;
                return 1;
            }
            if (!ctx->hasNumAcc || x > ctx->numAcc) {
                ctx->numAcc = x;
                ctx->hasNumAcc = true;
            }
            return 0;
        }
        case AggOp::MIN: {
            double x = 0.0;
            if (!asNumber(val, x)) {
                ctx->sawUnknown = true;
                return 1;
            }
            if (!ctx->hasNumAcc || x < ctx->numAcc) {
                ctx->numAcc = x;
                ctx->hasNumAcc = true;
            }
            return 0;
        }
        default:
            return 1;
    }
}

bool runBytecodeSlice(
    const CompiledProgram& program,
    const ResolvedExtTable* extTable,
    IItemDataSource& currentItem,
    IItemDataSource* elemItem,
    size_t startPc,
    size_t endPc,
    bool isLambda,
    FilterDecision* decision,
    VmValue* outLambdaValue,
    bool& itemViewFilled,
    GdsfItemViewV1& itemView,
    uint32_t& totalAggSteps,
    VmExecStats* stats,
    IReplicaEvaluator* replicaEvaluator) {
    VmValue stack[kMaxStackDepth];
    int sp = 0;
    size_t pc = startPc;
    const uint8_t* code = program.bytecode.data();
    IItemDataSource* activeItem = &currentItem;

    auto push = [&](const VmValue& v) {
        if (sp < kMaxStackDepth) stack[sp++] = v;
    };
    auto pop = [&]() -> VmValue {
        return (sp > 0) ? stack[--sp] : VmValue::makeUnknown();
    };

    while (pc < endPc) {
        if (stats) ++stats->instructionsExecuted;
        const Opcode op = static_cast<Opcode>(code[pc++]);
        switch (op) {
            case Opcode::NOP:
                break;

            case Opcode::PUSH_BOOL: {
                const uint8_t b = code[pc++];
                push(VmValue::makeBool(b != 0));
                break;
            }
            case Opcode::PUSH_I32: {
                int32_t v = 0;
                std::memcpy(&v, code + pc, 4);
                pc += 4;
                push(VmValue::makeI32(v));
                break;
            }
            case Opcode::PUSH_F32: {
                float v = 0.0f;
                std::memcpy(&v, code + pc, 4);
                pc += 4;
                push(std::isfinite(v) ? VmValue::makeF32(v) : VmValue::makeUnknown());
                break;
            }
            case Opcode::PUSH_NUM: {
                double v = 0.0;
                std::memcpy(&v, code + pc, 8);
                pc += 8;
                push(std::isfinite(v) ? VmValue::makeNumber(v) : VmValue::makeUnknown());
                break;
            }
            case Opcode::PUSH_STR: {
                uint32_t off = 0;
                std::memcpy(&off, code + pc, 4);
                pc += 4;
                push(VmValue::makeStr(program.getString(off)));
                break;
            }
            case Opcode::POP:
                (void)pop();
                break;
            case Opcode::SELECT_CTX: {
                const uint8_t slot = code[pc++];
                activeItem = (slot == 1 && elemItem != nullptr) ? elemItem : &currentItem;
                break;
            }

            case Opcode::LOAD_CLASS:
                push(VmValue::makeI32(activeItem->getClassification()));
                break;
            case Opcode::LOAD_DROP_CLASS:
                push(VmValue::makeI32(activeItem->getDropClassification()));
                break;
            case Opcode::LOAD_ITEM_TYPE:
                push(VmValue::makeI32(activeItem->getItemType()));
                break;
            case Opcode::LOAD_WEAPON_TYPE:
                push(VmValue::makeI32(activeItem->getWeaponType()));
                break;
            case Opcode::LOAD_ITEM_LEVEL:
                push(VmValue::makeI32(activeItem->getItemLevel()));
                break;
            case Opcode::LOAD_REQ_LEVEL:
                push(VmValue::makeI32(activeItem->getReqLevel()));
                break;
            case Opcode::HAS_FLAG: {
                const auto f = static_cast<ItemFlag>(code[pc++]);
                push(VmValue::makeBool(activeItem->hasFlag(f)));
                break;
            }
            case Opcode::MATCH_RECORD_SET: {
                const auto kind = static_cast<RecordKind>(code[pc++]);
                uint16_t setIdx = 0;
                std::memcpy(&setIdx, code + pc, 2);
                pc += 2;
                const std::string_view rec = activeItem->getRecordPath(kind);
                bool hit = false;
                if (!rec.empty()) {
                    hit = program.matchRecordSet(setIdx, rec, fnv1a64(rec));
                }
                push(VmValue::makeBool(hit));
                break;
            }
            case Opcode::LOAD_CHAR_STAT: {
                const uint8_t attrType = code[pc++];
                const uint8_t mode = code[pc++];
                push(VmValue::makeF32(activeItem->getCharStat(attrType, mode)));
                break;
            }
            case Opcode::LOAD_COMBAT_STAT: {
                const auto domain = static_cast<CombatDomain>(code[pc++]);
                const uint8_t combatType = code[pc++];
                const uint8_t dmgType = code[pc++];
                push(VmValue::makeF32(activeItem->getCombatStat(domain, combatType, dmgType)));
                break;
            }
            case Opcode::LOAD_SKILL_STAT: {
                const uint8_t skillType = code[pc++];
                const uint8_t isMod = code[pc++];
                push(VmValue::makeF32(activeItem->getSkillStat(skillType, isMod)));
                break;
            }
            case Opcode::LOAD_SHIELD_STAT: {
                const uint8_t field = code[pc++];
                push(VmValue::makeF32(activeItem->getShieldStat(field)));
                break;
            }
            case Opcode::LOAD_PET_CHAR_STAT: {
                const uint8_t attrType = code[pc++];
                const uint8_t mode = code[pc++];
                push(VmValue::makeF32(activeItem->getPetCharStat(attrType, mode)));
                break;
            }
            case Opcode::LOAD_PET_COMBAT_STAT: {
                const auto domain = static_cast<CombatDomain>(code[pc++]);
                const uint8_t combatType = code[pc++];
                const uint8_t dmgType = code[pc++];
                push(VmValue::makeF32(activeItem->getPetCombatStat(domain, combatType, dmgType)));
                break;
            }
            case Opcode::LOAD_CONVERSION: {
                const uint8_t scope = code[pc++];
                const uint8_t fromType = code[pc++];
                const uint8_t toType = code[pc++];
                push(VmValue::makeF32(activeItem->getConversion(scope, fromType, toType)));
                break;
            }
            case Opcode::LOAD_SKILL_AUGMENT: {
                const auto mode = static_cast<SkillAugmentMode>(code[pc++]);
                uint16_t setIdx = 0;
                std::memcpy(&setIdx, code + pc, 2);
                pc += 2;
                if (mode == SkillAugmentMode::ALL_SKILLS) {
                    push(VmValue::makeI32(activeItem->getAllSkillAugment()));
                } else if (mode == SkillAugmentMode::HAS_SKILL_MOD_SET) {
                    push(VmValue::makeBool(activeItem->getSkillAugmentForSet(mode, program, setIdx) != 0));
                } else {
                    push(VmValue::makeI32(activeItem->getSkillAugmentForSet(mode, program, setIdx)));
                }
                break;
            }
            case Opcode::LOAD_PROP_HASH: {
                uint64_t keyHash = 0;
                std::memcpy(&keyHash, code + pc, 8);
                pc += 8;
                push(lookupVirtualItemProp(keyHash, *activeItem));
                break;
            }

            case Opcode::ADD_F:
            case Opcode::SUB_F:
            case Opcode::MUL_F:
            case Opcode::DIV_F:
            case Opcode::MIN_F:
            case Opcode::MAX_F: {
                const VmValue rhs = pop();
                const VmValue lhs = pop();
                double a = 0.0, b = 0.0;
                if (!asNumber(lhs, a) || !asNumber(rhs, b)) {
                    push(VmValue::makeUnknown());
                } else if (op == Opcode::DIV_F) {
                    if (std::fabs(b) <= 1e-12) {
                        push(VmValue::makeUnknown());
                    } else {
                        const double r = a / b;
                        push(std::isfinite(r) ? VmValue::makeNumber(r) : VmValue::makeUnknown());
                    }
                } else {
                    double r = 0.0;
                    if (op == Opcode::ADD_F) r = a + b;
                    else if (op == Opcode::SUB_F) r = a - b;
                    else if (op == Opcode::MUL_F) r = a * b;
                    else if (op == Opcode::MIN_F) r = std::min(a, b);
                    else r = std::max(a, b);
                    push(std::isfinite(r) ? VmValue::makeNumber(r) : VmValue::makeUnknown());
                }
                break;
            }

            case Opcode::NEG_F: {
                const VmValue v = pop();
                double a = 0.0;
                if (!asNumber(v, a)) push(VmValue::makeUnknown());
                else push(VmValue::makeNumber(-a));
                break;
            }

            case Opcode::CMP_EQ:
            case Opcode::CMP_NE:
            case Opcode::CMP_GT:
            case Opcode::CMP_GE:
            case Opcode::CMP_LT:
            case Opcode::CMP_LE: {
                const VmValue rhs = pop();
                const VmValue lhs = pop();
                push(compareValues(op, lhs, rhs));
                break;
            }

            case Opcode::NOT: {
                const VmValue v = pop();
                if (v.tag == GDSF_VAL_UNKNOWN) {
                    push(VmValue::makeUnknown());
                } else {
                    push(VmValue::makeBool(!asTruthy(v)));
                }
                break;
            }

            case Opcode::OR_MERGE: {
                const VmValue rhs = pop();
                const VmValue lhs = pop();
                if (asTruthy(lhs) || asTruthy(rhs)) {
                    push(VmValue::makeBool(true));
                } else if (lhs.tag == GDSF_VAL_UNKNOWN || rhs.tag == GDSF_VAL_UNKNOWN) {
                    push(VmValue::makeUnknown());
                } else {
                    push(VmValue::makeBool(false));
                }
                break;
            }

            case Opcode::JMP_FWD: {
                uint16_t rel = 0;
                std::memcpy(&rel, code + pc, 2);
                pc += 2 + rel;
                break;
            }
            case Opcode::JMP_IF_FALSE_PEEK: {
                uint16_t rel = 0;
                std::memcpy(&rel, code + pc, 2);
                pc += 2;
                const VmValue top = (sp > 0) ? stack[sp - 1] : VmValue::makeUnknown();
                if (!asTruthy(top)) pc += rel;
                break;
            }
            case Opcode::JMP_IF_TRUE_PEEK: {
                uint16_t rel = 0;
                std::memcpy(&rel, code + pc, 2);
                pc += 2;
                const VmValue top = (sp > 0) ? stack[sp - 1] : VmValue::makeUnknown();
                if (asTruthy(top)) pc += rel;
                break;
            }
            case Opcode::JMP_IF_FALSE_POP: {
                uint16_t rel = 0;
                std::memcpy(&rel, code + pc, 2);
                pc += 2;
                const VmValue v = pop();
                if (!asTruthy(v)) pc += rel;
                break;
            }

            case Opcode::EXT_IS_READY: {
                uint16_t slotIdx = 0;
                std::memcpy(&slotIdx, code + pc, 2);
                pc += 2;
                bool ready = false;
                if (extTable && slotIdx < extTable->slots.size()) {
                    const auto& slot = extTable->slots[slotIdx];
                    ready = (slot.providerRegistered || slot.fn != nullptr || slot.collectionFn != nullptr) &&
                            (!slot.tripped || !slot.tripped->load(std::memory_order_acquire));
                }
                push(VmValue::makeBool(ready));
                break;
            }

            case Opcode::CALL_EXT: {
                uint16_t slotIdx = 0;
                std::memcpy(&slotIdx, code + pc, 2);
                pc += 2;
                const uint8_t argc = code[pc++];

                VmValue rawArgs[kMaxExtArgs]{};
                bool anyUnknownArg = false;
                for (int i = static_cast<int>(argc) - 1; i >= 0; --i) {
                    rawArgs[i] = pop();
                    if (rawArgs[i].tag == GDSF_VAL_UNKNOWN) anyUnknownArg = true;
                }

                if (anyUnknownArg || !extTable || slotIdx >= extTable->slots.size()) {
                    push(VmValue::makeUnknown());
                    break;
                }
                const auto& slot = extTable->slots[slotIdx];
                if (!slot.fn || (slot.tripped && slot.tripped->load(std::memory_order_acquire))) {
                    push(VmValue::makeUnknown());
                    break;
                }

                GdsfExtValue extArgs[kMaxExtArgs]{};
                bool marshalOk = true;
                for (uint32_t i = 0; i < argc; ++i) {
                    if (!marshalExtArg(rawArgs[i], slot.argTypes[i], extArgs[i])) {
                        marshalOk = false;
                        break;
                    }
                }
                if (!marshalOk) {
                    push(VmValue::makeUnknown());
                    break;
                }

                if (!itemViewFilled) {
                    itemView = {};
                    itemView.structSize = sizeof(GdsfItemViewV1);
                    currentItem.fillItemView(itemView);
                    itemViewFilled = true;
                }

                GdsfExtValue outVal{};
                outVal.type = GDSF_VAL_UNKNOWN;
                const int32_t status = slot.fn(&itemView, extArgs, argc, &outVal, slot.userData);
                if (status == GDSF_EXT_OK) {
                    if (slot.consecutiveErrors) {
                        slot.consecutiveErrors->store(0, std::memory_order_relaxed);
                    }
                    push(unmarshalExtValue(outVal));
                } else {
                    if (status == GDSF_EXT_ERROR && slot.consecutiveErrors && slot.tripped) {
                        const uint32_t errs = slot.consecutiveErrors->fetch_add(1, std::memory_order_acq_rel) + 1;
                        if (errs >= kExtMaxConsecutiveErrors) {
                            slot.tripped->store(true, std::memory_order_release);
                        }
                    }
                    push(VmValue::makeUnknown());
                }
                break;
            }

            case Opcode::AGG_EXT: {
                uint16_t slotIdx = 0, lambdaId = 0;
                std::memcpy(&slotIdx, code + pc, 2);
                const uint8_t argc = code[pc + 2];
                const auto aggOp = static_cast<AggOp>(code[pc + 3]);
                std::memcpy(&lambdaId, code + pc + 4, 2);
                const uint8_t hasDefault = code[pc + 6];
                pc += 7;

                const VmValue defaultVal = hasDefault ? pop() : VmValue::makeUnknown();
                VmValue rawArgs[kMaxExtArgs]{};
                bool anyUnknownArg = false;
                for (int i = static_cast<int>(argc) - 1; i >= 0; --i) {
                    rawArgs[i] = pop();
                    if (rawArgs[i].tag == GDSF_VAL_UNKNOWN) anyUnknownArg = true;
                }

                if (anyUnknownArg || !extTable || slotIdx >= extTable->slots.size() || lambdaId >= program.lambdas.size()) {
                    push(VmValue::makeUnknown());
                    break;
                }
                const auto& slot = extTable->slots[slotIdx];
                if (!slot.collectionFn || (slot.tripped && slot.tripped->load(std::memory_order_acquire))) {
                    push(VmValue::makeUnknown());
                    break;
                }

                GdsfExtValue extArgs[kMaxExtArgs]{};
                bool marshalOk = true;
                for (uint32_t i = 0; i < argc; ++i) {
                    if (!marshalExtArg(rawArgs[i], slot.argTypes[i], extArgs[i])) {
                        marshalOk = false;
                        break;
                    }
                }
                if (!marshalOk) {
                    push(VmValue::makeUnknown());
                    break;
                }

                if (!itemViewFilled) {
                    itemView = {};
                    itemView.structSize = sizeof(GdsfItemViewV1);
                    currentItem.fillItemView(itemView);
                    itemViewFilled = true;
                }

                AggRunContext aggCtx;
                aggCtx.program = &program;
                aggCtx.extTable = extTable;
                aggCtx.currentItem = &currentItem;
                aggCtx.replicaEvaluator = replicaEvaluator;
                aggCtx.lambda = program.lambdas[lambdaId];
                aggCtx.op = aggOp;
                aggCtx.itemViewFilled = &itemViewFilled;
                aggCtx.itemView = &itemView;
                aggCtx.totalAggSteps = &totalAggSteps;
                aggCtx.stats = stats;
                aggCtx.boolAcc = (aggOp == AggOp::ALL);

                const int32_t status = slot.collectionFn(
                    &itemView, extArgs, argc, &aggregateVisitor, &aggCtx, slot.userData);
                if (status != GDSF_EXT_OK) {
                    if (status == GDSF_EXT_ERROR && slot.consecutiveErrors && slot.tripped) {
                        const uint32_t errs = slot.consecutiveErrors->fetch_add(1, std::memory_order_acq_rel) + 1;
                        if (errs >= kExtMaxConsecutiveErrors) {
                            slot.tripped->store(true, std::memory_order_release);
                        }
                    }
                    push(VmValue::makeUnknown());
                    break;
                }

                if (slot.consecutiveErrors) {
                    slot.consecutiveErrors->store(0, std::memory_order_relaxed);
                }

                if (aggCtx.sawUnknown || aggCtx.truncated) {
                    push(VmValue::makeUnknown());
                    break;
                }

                switch (aggOp) {
                    case AggOp::ALL:
                    case AggOp::ANY:
                        push(VmValue::makeBool(aggCtx.boolAcc));
                        break;
                    case AggOp::COUNT:
                    case AggOp::SUM:
                        push(VmValue::makeNumber(aggCtx.numAcc));
                        break;
                    case AggOp::MAX:
                    case AggOp::MIN:
                        if (aggCtx.hasNumAcc) push(VmValue::makeNumber(aggCtx.numAcc));
                        else if (hasDefault) push(defaultVal);
                        else push(VmValue::makeUnknown());
                        break;
                    default:
                        push(VmValue::makeUnknown());
                        break;
                }
                break;
            }

            case Opcode::SET_ACTION: {
                const auto kind = static_cast<ActionKind>(code[pc++]);
                const uint8_t val = code[pc++];
                if (decision) {
                    decision->matched = true;
                    switch (kind) {
                        case ActionKind::VISIBILITY: decision->visibility = static_cast<VisibilityAction>(val); break;
                        case ActionKind::BEAM:       decision->beam = static_cast<BeamStyle>(val); break;
                        case ActionKind::MINIMAP:    decision->minimap = static_cast<MinimapStyle>(val); break;
                        case ActionKind::SOUND:      decision->sound = static_cast<SoundStyle>(val); break;
                        case ActionKind::COLOR:      decision->color = val; break;
                        default: break;
                    }
                }
                break;
            }

            case Opcode::HALT: {
                uint16_t ruleIdx = 0xFFFF;
                std::memcpy(&ruleIdx, code + pc, 2);
                if (decision) {
                    decision->matched = true;
                    decision->matchedRule = ruleIdx;
                }
                return true;
            }

            case Opcode::END_PRECISION:
                return false;
        }
    }

    if (isLambda && outLambdaValue) {
        *outLambdaValue = (sp > 0) ? stack[sp - 1] : VmValue::makeUnknown();
    }
    return false;
}

}  // namespace

FilterDecision executeProgram(
    const CompiledProgram& program,
    const ResolvedExtTable* extTable,
    IItemDataSource& item,
    VmExecStats* outStats,
    IReplicaEvaluator* replicaEvaluator) {
    FilterDecision decision;
    decision.visibility = program.fallbackMode;

    bool itemViewFilled = false;
    GdsfItemViewV1 itemView{};
    uint32_t totalAggSteps = 0;

    // 阶段 1：精准规则 O(1) 哈希直达
    if (!program.precisionEntries.empty()) {
        const std::string_view baseRec = item.getRecordPath(RecordKind::BASE);
        if (const auto* pe = program.findPrecisionEntry(baseRec)) {
            if (runBytecodeSlice(program, extTable, item, nullptr, pe->entryPc, pe->endPc,
                                 false, &decision, nullptr, itemViewFilled, itemView, totalAggSteps, outStats,
                                 replicaEvaluator)) {
                return decision;
            }
        }
    }

    // 阶段 2：通用规则段顺序遍历
    if (program.generalEntryPc < program.generalEndPc) {
        (void)runBytecodeSlice(program, extTable, item, nullptr, program.generalEntryPc, program.generalEndPc,
                               false, &decision, nullptr, itemViewFilled, itemView, totalAggSteps, outStats,
                               replicaEvaluator);
    }

    return decision;
}

}  // namespace vm
}  // namespace gdsf
