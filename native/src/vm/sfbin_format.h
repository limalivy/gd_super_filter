#pragma once
// .sfbin 二进制规则字节码格式定义与哈希/CRC32 工具（纯 C++17，无平台头依赖）
// 所有字段与 spec/vm_spec.json 严格保持一致。

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace gdsf {
namespace vm {

constexpr char kSfbinMagic[4] = {'G', 'D', 'S', 'F'};
constexpr uint16_t kSfbinFormatVersion = 3;
constexpr uint16_t kSfbinVmSpecVersion = 3;
constexpr uint8_t kMaxStackDepth = 64;
constexpr uint32_t kMaxBytecodeSize = 262144;
constexpr uint32_t kMaxExtArgs = 8;
constexpr uint32_t kMaxAggregateItems = 4096;
constexpr uint32_t kMaxTotalAggregateSteps = 8192;

enum class Opcode : uint8_t {
    NOP               = 0,
    PUSH_BOOL         = 1,   // u8
    PUSH_I32          = 2,   // i32
    PUSH_F32          = 3,   // f32
    PUSH_STR          = 4,   // u32 strOff
    POP               = 5,
    PUSH_NUM          = 6,   // f64 (IEEE-754 double，统一无类型负担数值)
    SELECT_CTX        = 7,   // u8 slot (0=当前装备 item, 1=聚合元素 x)

    LOAD_CLASS        = 16,
    LOAD_DROP_CLASS   = 17,
    LOAD_ITEM_TYPE    = 18,
    LOAD_WEAPON_TYPE  = 19,
    LOAD_ITEM_LEVEL   = 20,
    LOAD_REQ_LEVEL    = 21,
    HAS_FLAG          = 22,  // u8 flagId
    MATCH_RECORD_SET  = 23,  // u8 kind, u16 setIdx
    LOAD_CHAR_STAT    = 24,  // u8 attrType, u8 mode (0=Val, 1=Mod, 2=Mult)
    LOAD_COMBAT_STAT  = 25,  // u8 domain, u8 combatType, u8 dmgType
    LOAD_SKILL_STAT   = 26,  // u8 skillAttrType, u8 isMod
    LOAD_SHIELD_STAT  = 27,  // u8 field (0=chance,1=defense,2=absorb,3=recovery)
    LOAD_PET_CHAR_STAT   = 28, // u8 attrType, u8 mode
    LOAD_PET_COMBAT_STAT = 29, // u8 domain, u8 combatType, u8 dmgType
    LOAD_CONVERSION      = 30, // u8 scope (0=player,1=pet), u8 fromType, u8 toType
    LOAD_SKILL_AUGMENT   = 31, // u8 mode (0=all,1=masterySet,2=skillSet,3=hasSkillModSet), u16 setIdx

    ADD_F             = 32,
    SUB_F             = 33,
    MIN_F             = 34,
    MAX_F             = 35,
    LOAD_PROP_HASH    = 36,  // u64 keyHash (虚拟 item Map 静态函数指针分发)
    MUL_F             = 37,  // f64 *
    DIV_F             = 38,  // f64 / (除零产生 Unknown)
    NEG_F             = 39,  // f64 一元取负

    CMP_EQ            = 40,
    CMP_NE            = 41,
    CMP_GT            = 42,
    CMP_GE            = 43,
    CMP_LT            = 44,
    CMP_LE            = 45,

    NOT               = 48,
    OR_MERGE          = 49,  // Kleene 三值逻辑合并 (lhs || rhs)，保留 Unknown 传播
    JMP_FWD           = 50,  // u16 rel (严格向前)
    JMP_IF_FALSE_PEEK = 51,  // u16 rel
    JMP_IF_TRUE_PEEK  = 52,  // u16 rel
    JMP_IF_FALSE_POP  = 53,  // u16 rel

    EXT_IS_READY      = 60,  // u16 importSlot
    CALL_EXT          = 61,  // u16 importSlot, u8 argc
    AGG_EXT           = 62,  // u16 importSlot, u8 argc, u8 aggOp, u16 lambdaId, u8 hasDefault

    SET_ACTION        = 70,  // u8 actionKind, u8 value
    HALT              = 71,  // u16 ruleIndex
    END_PRECISION     = 72,  // 精准规则无分支命中时退出精准段，回落至通用规则段
};

enum class ItemFlag : uint8_t {
    IS_MI             = 0,
    IS_DOUBLE_RARE    = 1,
    IS_MI_DOUBLE_RARE = 2,
    IS_SET            = 3,
    IS_ASCENDED       = 4,
    HAS_PET_BONUS     = 5,
    HAS_MY_MASTERY    = 6,
    HAS_OTHER_MASTERY = 7,
    IS_2H_MELEE       = 8,
    HAS_RETALIATION   = 9,
    COUNT             = 10,
};

enum class RecordKind : uint8_t {
    BASE      = 0,
    PREFIX    = 1,
    SUFFIX    = 2,
    SET       = 3,
    ASCENDANT = 4,
    COUNT     = 5,
};

enum class CombatDomain : uint8_t {
    OFFENSE_MIN           = 0,
    OFFENSE_MAX           = 1,
    OFFENSE_MOD           = 2,
    DEFENSE               = 3,
    DEFENSE_MOD           = 4,
    RETAL_MIN             = 5,
    RETAL_MOD             = 6,
    DEFENSE_CAP           = 7,
    DEFENSE_EFFECTIVE     = 8,
    OFFENSE_MOD_EFFECTIVE = 9,
    DEFENSE_CAP_EFFECTIVE = 10,
    OFFENSE_DUR_MOD       = 11,  // DoT 持续时间加成% (CombatAttributeAccumulator::GetTotalDurationModifierType)
    DEFENSE_DUR           = 12,  // 缩短所受 DoT 持续时间% (DefenseAttributeDur_*::GetTotalDefense durOut)
    COUNT                 = 13,
};

enum class SkillAugmentMode : uint8_t {
    ALL_SKILLS       = 0,
    MASTERY_SET      = 1,
    SKILL_SET        = 2,
    HAS_SKILL_MOD_SET = 3,
    COUNT            = 4,
};

enum class AggOp : uint8_t {
    ALL   = 0,
    ANY   = 1,
    COUNT = 2,
    SUM   = 3,
    MAX   = 4,
    MIN   = 5,
    COUNT_ENUM = 6,
};

enum class ActionKind : uint8_t {
    VISIBILITY = 0,
    BEAM       = 1,
    MINIMAP    = 2,
    SOUND      = 3,
    COLOR      = 4,
    COUNT      = 5,
};

enum class VisibilityAction : uint8_t {
    VANILLA = 0,
    SHOW    = 1,
    HIDE    = 2,
};

enum class BeamStyle : uint8_t {
    KEEP                  = 0,
    NONE                  = 1,
    EPIC                  = 2,
    LEGENDARY             = 3,
    DOUBLE_RARE           = 4,
    MI_DOUBLE_RARE        = 5,
    ASCENDANT_DOUBLE_RARE = 6,
    COUNT                 = 7,
};

enum class MinimapStyle : uint8_t {
    KEEP           = 0,
    NONE           = 1,
    EPIC           = 2,
    LEGENDARY      = 3,
    DOUBLE_RARE    = 4,
    MI_DOUBLE_RARE = 5,
    COUNT          = 6,
};

enum class SoundStyle : uint8_t {
    KEEP           = 0,
    NONE           = 1,
    LEGENDARY      = 2,
    DOUBLE_RARE    = 3,
    MI_DOUBLE_RARE = 4,
    COUNT          = 5,
};

struct FilterDecision {
    VisibilityAction visibility = VisibilityAction::VANILLA;
    BeamStyle        beam       = BeamStyle::KEEP;
    MinimapStyle     minimap    = MinimapStyle::KEEP;
    SoundStyle       sound      = SoundStyle::KEEP;
    uint8_t          color      = 0;        // 0 = keep
    uint16_t         matchedRule = 0xFFFF;  // 0xFFFF = fallback / no rule halted
    bool             matched     = false;
};

#pragma pack(push, 1)
struct SfbinHeader {
    char     magic[4];
    uint16_t formatVersion;
    uint16_t vmSpecVersion;
    uint32_t flags;
    uint32_t crc32;
    uint8_t  fallbackMode;   // 0=vanilla, 1=show, 2=hide
    uint8_t  maxStackDepth;
    uint16_t reserved;
    uint32_t ruleCount;
    uint64_t requiredCapsMask;
    uint32_t stringPoolOff;
    uint32_t stringPoolSize;
    uint32_t recordSetOff;
    uint32_t recordSetSize;
    uint32_t extImportOff;
    uint32_t extImportSize;
    uint32_t bytecodeOff;
    uint32_t bytecodeSize;
    uint32_t precisionTableOff;
    uint32_t precisionTableSize;
    uint32_t generalEntryPc;
    uint32_t generalEndPc;
    uint32_t lambdaTableOff;
    uint32_t lambdaTableSize;
    uint32_t reserved3;
    uint32_t reserved4;
};

struct PrecisionTableDiskEntry {
    uint64_t baseRecordHash;
    uint32_t baseStrOff;
    uint32_t entryPc;
    uint16_t ruleIdx;
    uint16_t reserved;
};

struct LambdaTableDiskEntry {
    uint32_t startPc;
    uint32_t endPc;
    uint8_t  returnKind;
    uint8_t  reserved[3];
};
#pragma pack(pop)

static_assert(sizeof(SfbinHeader) == 96, "SfbinHeader must be exactly 96 bytes");
static_assert(sizeof(PrecisionTableDiskEntry) == 20, "PrecisionTableDiskEntry must be 20 bytes");
static_assert(sizeof(LambdaTableDiskEntry) == 12, "LambdaTableDiskEntry must be 12 bytes");

// 规范化 DBR 记录路径（ASCII 小写 + 统一 '/' 分隔符）
inline std::string normalizeRecordPath(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c == '\\') {
            out.push_back('/');
        } else if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// FNV-1a 64-bit 哈希（与 C# 编译器保持逐字节一致）
inline uint64_t fnv1a64(std::string_view s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

// 标准 IEEE 802.3 CRC32（与 C# 编译器一致）
inline uint32_t computeCrc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

// 返回指定 Opcode 的操作数字节长度；非法 Opcode 返回 -1
inline int opcodeOperandBytes(Opcode op) {
    switch (op) {
        case Opcode::NOP:
        case Opcode::POP:
        case Opcode::LOAD_CLASS:
        case Opcode::LOAD_DROP_CLASS:
        case Opcode::LOAD_ITEM_TYPE:
        case Opcode::LOAD_WEAPON_TYPE:
        case Opcode::LOAD_ITEM_LEVEL:
        case Opcode::LOAD_REQ_LEVEL:
        case Opcode::ADD_F:
        case Opcode::SUB_F:
        case Opcode::MUL_F:
        case Opcode::DIV_F:
        case Opcode::NEG_F:
        case Opcode::MIN_F:
        case Opcode::MAX_F:
        case Opcode::CMP_EQ:
        case Opcode::CMP_NE:
        case Opcode::CMP_GT:
        case Opcode::CMP_GE:
        case Opcode::CMP_LT:
        case Opcode::CMP_LE:
        case Opcode::NOT:
        case Opcode::OR_MERGE:
        case Opcode::END_PRECISION:
            return 0;
        case Opcode::PUSH_BOOL:
        case Opcode::SELECT_CTX:
        case Opcode::HAS_FLAG:
            return 1;
        case Opcode::LOAD_CHAR_STAT:
        case Opcode::LOAD_SKILL_STAT:
        case Opcode::LOAD_PET_CHAR_STAT:
        case Opcode::SET_ACTION:
        case Opcode::JMP_FWD:
        case Opcode::JMP_IF_FALSE_PEEK:
        case Opcode::JMP_IF_TRUE_PEEK:
        case Opcode::JMP_IF_FALSE_POP:
        case Opcode::EXT_IS_READY:
        case Opcode::HALT:
            return 2;
        case Opcode::LOAD_SHIELD_STAT:
            return 1;
        case Opcode::MATCH_RECORD_SET:
        case Opcode::LOAD_COMBAT_STAT:
        case Opcode::LOAD_PET_COMBAT_STAT:
        case Opcode::LOAD_CONVERSION:
        case Opcode::LOAD_SKILL_AUGMENT:
        case Opcode::CALL_EXT:
            return 3;
        case Opcode::PUSH_I32:
        case Opcode::PUSH_F32:
        case Opcode::PUSH_STR:
            return 4;
        case Opcode::AGG_EXT:
            return 7;
        case Opcode::PUSH_NUM:
        case Opcode::LOAD_PROP_HASH:
            return 8;
    }
    return -1;
}

}  // namespace vm
}  // namespace gdsf
