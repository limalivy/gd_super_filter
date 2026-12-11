#pragma once
// Grim Dawn v1.3.1.2 (x64) 跨 ABI 数据结构布局与 MSVC 字符串内存辅助。
// 所有偏移均由 Game.dll / Engine.dll 反汇编实证并经 static_assert 校验。

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace gdsf {
namespace game {

#pragma pack(push, 8)
struct MsvcString {
    union {
        char  buf[16];
        char* ptr;
    };
    size_t size;
    size_t cap;

    const char* c_str() const {
        if (cap < 16) return buf;
        return ptr ? ptr : "";
    }
    std::string toStdString() const {
        if (size == 0 || size > 65536) return {};
        const char* p = c_str();
        return p ? std::string(p, size) : std::string();
    }
};
static_assert(sizeof(MsvcString) == 32, "MSVC std::string 必须为 32 字节");

struct MsvcWString {
    union {
        uint16_t  buf[8];
        uint16_t* ptr;
    };
    size_t size;
    size_t cap;
};
static_assert(sizeof(MsvcWString) == 32, "MSVC std::wstring 必须为 32 字节");

struct GameRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};
static_assert(sizeof(GameRect) == 16, "GAME::Rect 必须为 16 字节");

struct GameColor {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};
static_assert(sizeof(GameColor) == 16, "GAME::Color 必须为 16 字节");

struct GameVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};
static_assert(sizeof(GameVec3) == 12, "GAME::Vec3 必须为 12 字节");

// GAME::ItemReplicaInfo (sizeof == 0x190，对齐 v1.3.1.2)
struct ItemReplicaInfo {
    uint32_t   id;
    uint32_t   pad0;
    MsvcString baseRecord;
    MsvcString prefixRecord;
    MsvcString suffixRecord;
    uint32_t   seed;
    uint32_t   pad1;
    MsvcString modifierRecord;
    MsvcString materiaRecord;
    MsvcString relicBonus;
    uint32_t   relicSeed;
    uint32_t   pad2;
    MsvcString enchantmentRecord;
    uint32_t   enchantmentLevel;
    uint32_t   enchantmentSeed;
    MsvcString transmuteRecord;
    MsvcString ascendant1;
    MsvcString ascendant2;
    uint32_t   var1;
    float      velocity[3];
    uint32_t   owner;
    uint32_t   unknownDropData;
    uint32_t   stackSize;
    uint32_t   seedRerolls;
    uint32_t   affixRerolls;
    uint32_t   unknownFoa1;
    uint32_t   unknownFoa2;
};
#pragma pack(pop)

static_assert(sizeof(ItemReplicaInfo) == 0x190, "ItemReplicaInfo 布局必须等于 0x190");
static_assert(offsetof(ItemReplicaInfo, baseRecord) == 0x008, "baseRecord 偏移");
static_assert(offsetof(ItemReplicaInfo, prefixRecord) == 0x028, "prefixRecord 偏移");
static_assert(offsetof(ItemReplicaInfo, suffixRecord) == 0x048, "suffixRecord 偏移");
static_assert(offsetof(ItemReplicaInfo, ascendant1) == 0x120, "ascendant1 偏移");
static_assert(offsetof(ItemReplicaInfo, ascendant2) == 0x140, "ascendant2 偏移");

// 四大 Accumulator 原生缓冲尺寸（均由 Game.dll 构造函数反汇编实证）
struct alignas(16) CharAttrAccumBuf {
    uint8_t raw[0x340];
};
struct alignas(16) CombatAttrAccumBuf {
    uint8_t raw[0x80];
};
struct alignas(16) SkillAttrAccumBuf {
    uint8_t raw[0x60];
};
struct alignas(8) ConvAttrAccumBuf {
    uint8_t raw[0x18];
};
static_assert(sizeof(CharAttrAccumBuf) == 0x340);
static_assert(sizeof(CombatAttrAccumBuf) == 0x80);
static_assert(sizeof(SkillAttrAccumBuf) == 0x60);
static_assert(sizeof(ConvAttrAccumBuf) == 0x18);

// ItemEquipment+0x1468 (ItemSkillAugment) 内技能/专精加成条目（步长 0x38，实证自 0x18034cf10）
#pragma pack(push, 8)
struct SkillAugmentEntry {
    MsvcString record;         // +0x00 (0x20)
    uint32_t*  levelsBegin;    // +0x20
    uint32_t*  levelsEnd;      // +0x28
    uint32_t*  levelsCap;      // +0x30
};
static_assert(sizeof(SkillAugmentEntry) == 0x38, "SkillAugmentEntry 必须为 0x38 字节");

// ConversionAttributeAccumulator::Data（实证自 AddAttribute 0x18017d650）
struct ConversionTarget {
    int32_t toType;
    float   percentage;
};
struct ConversionData {
    int32_t           fromType;   // +0x00
    int32_t           pad0;       // +0x04
    ConversionTarget* begin;      // +0x08
    ConversionTarget* end;        // +0x10
    ConversionTarget* cap;        // +0x18
    uint64_t          weight;     // +0x20
};
static_assert(sizeof(ConversionData) == 0x28, "ConversionData 必须为 0x28 字节");

// GAME::RacialBonus 布局（实证自 ContributeRacialBonusDamage 0x18033F620 / RacialBonus::Load 0x180428C20）
struct RacialBonusRaw {
    void*       vtable;          // +0x00
    MsvcString* racesBegin;      // +0x08
    MsvcString* racesEnd;        // +0x10
    MsvcString* racesCap;        // +0x18
    float*      absDmgBegin;     // +0x20
    float*      absDmgEnd;       // +0x28
    float*      absDmgCap;       // +0x30
    float*      pctDmgBegin;     // +0x38
    float*      pctDmgEnd;       // +0x40
    float*      pctDmgCap;       // +0x48
    float*      absDefBegin;     // +0x50
    float*      absDefEnd;       // +0x58
    float*      absDefCap;       // +0x60
    float*      pctDefBegin;     // +0x68
    float*      pctDefEnd;       // +0x70
    float*      pctDefCap;       // +0x78
};
static_assert(sizeof(RacialBonusRaw) == 0x80, "RacialBonusRaw 必须为 0x80 字节");
static_assert(offsetof(RacialBonusRaw, racesBegin)  == 0x08, "racesBegin 偏移");
static_assert(offsetof(RacialBonusRaw, pctDmgBegin) == 0x38, "pctDmgBegin 偏移");
static_assert(offsetof(RacialBonusRaw, pctDefBegin) == 0x68, "pctDefBegin 偏移");
#pragma pack(pop)

// MSVC UCRT _Allocate<16> / _Deallocate<16> 兼容分配与释放（与 Game.dll / Engine.dll 共享动态 UCRT 堆）
inline void* msvcAllocate(size_t bytes) {
    if (bytes == 0) return nullptr;
    if (bytes >= 4096) {
        if (bytes > SIZE_MAX - 0x27) return nullptr;
        void* raw = std::malloc(bytes + 0x27);
        if (!raw) return nullptr;
        const uintptr_t aligned = (reinterpret_cast<uintptr_t>(raw) + 0x27u) & ~uintptr_t(0x1Fu);
        *reinterpret_cast<void**>(aligned - sizeof(void*)) = raw;
        return reinterpret_cast<void*>(aligned);
    }
    return std::malloc(bytes);
}

inline void msvcDeallocate(void* ptr, size_t bytes) {
    if (!ptr) return;
    if (bytes >= 4096) {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if ((addr & 0x1Fu) != 0) return;
        const uintptr_t raw = reinterpret_cast<uintptr_t*>(ptr)[-1];
        if (raw && addr > raw && addr - raw <= 0x27u) {
            std::free(reinterpret_cast<void*>(raw));
            return;
        }
        return;
    }
    std::free(ptr);
}

inline void initEmptyMsvcString(MsvcString& s) {
    std::memset(&s, 0, sizeof(s));
    s.cap = 15;
}

inline void writeMsvcString(MsvcString& dst, const char* src) {
    std::memset(&dst, 0, sizeof(dst));
    if (!src || src[0] == '\0') {
        dst.cap = 15;
        return;
    }
    const size_t len = std::strlen(src);
    if (len <= 15) {
        std::memcpy(dst.buf, src, len);
        dst.size = len;
        dst.cap = 15;
    } else {
        char* p = static_cast<char*>(msvcAllocate(len + 1));
        if (!p) {
            dst.cap = 15;
            return;
        }
        std::memcpy(p, src, len);
        p[len] = '\0';
        dst.ptr = p;
        dst.size = len;
        dst.cap = len;
    }
}

inline void freeMsvcString(MsvcString& s) {
    if (s.cap >= 16 && s.cap < (1u << 20) && s.ptr) {
        msvcDeallocate(s.ptr, s.cap + 1);
    }
    initEmptyMsvcString(s);
}

// 构造只读兼容 MSVC std::string（供传给只读 const std::string& 游戏接口）
// 长串需在对象析构前保持存活，故使用 RAII 封装
struct ScopedMsvcString {
    MsvcString  ms{};
    std::string backing;

    explicit ScopedMsvcString(const std::string& src) : backing(src) {
        std::memset(&ms, 0, sizeof(ms));
        ms.size = backing.size();
        if (backing.size() < 16) {
            if (!backing.empty()) std::memcpy(ms.buf, backing.data(), backing.size());
            ms.buf[backing.size()] = '\0';
            ms.cap = 15;
        } else {
            ms.ptr = backing.empty() ? nullptr : &backing[0];
            ms.cap = backing.size();
        }
    }
    const MsvcString* get() const { return &ms; }
};

inline void initEmptyReplica(ItemReplicaInfo& r) {
    std::memset(&r, 0, sizeof(r));
    initEmptyMsvcString(r.baseRecord);
    initEmptyMsvcString(r.prefixRecord);
    initEmptyMsvcString(r.suffixRecord);
    initEmptyMsvcString(r.modifierRecord);
    initEmptyMsvcString(r.materiaRecord);
    initEmptyMsvcString(r.relicBonus);
    initEmptyMsvcString(r.enchantmentRecord);
    initEmptyMsvcString(r.transmuteRecord);
    initEmptyMsvcString(r.ascendant1);
    initEmptyMsvcString(r.ascendant2);
}

inline void freeReplica(ItemReplicaInfo& r) {
    freeMsvcString(r.baseRecord);
    freeMsvcString(r.prefixRecord);
    freeMsvcString(r.suffixRecord);
    freeMsvcString(r.modifierRecord);
    freeMsvcString(r.materiaRecord);
    freeMsvcString(r.relicBonus);
    freeMsvcString(r.enchantmentRecord);
    freeMsvcString(r.transmuteRecord);
    freeMsvcString(r.ascendant1);
    freeMsvcString(r.ascendant2);
}

// 关键对象偏移常量（v1.3.1.2 实证）
constexpr size_t kOffItemClassEffective      = 0x878;   // int32
constexpr size_t kOffItemClassBase           = 0x87C;   // int32
constexpr size_t kOffItemPrefixClass         = 0x880;   // int32
constexpr size_t kOffItemSuffixClass         = 0x884;   // int32
constexpr size_t kOffItemBeamLoop            = 0xB78;   // EffectEntity*
constexpr size_t kOffItemBeamEnd             = 0xB80;   // EffectEntity*
constexpr size_t kOffItemBeamRequested       = 0xB88;   // uint8_t
constexpr size_t kOffItemEquipRacialBonuses  = 0x1388;  // mem::vector<RacialBonus*> (实证自 ContributeRacialBonusDamage 0x18033F620)
constexpr size_t kOffItemEquipPetBonuses     = 0x13A0;  // mem::vector<PetBonus*> (pb+0x28 为 AttributeSet)
constexpr size_t kOffItemEquipSetPtr         = 0x1458;  // ItemSet*
constexpr size_t kOffItemEquipSkillAugment   = 0x1468;  // ItemSkillAugment (+0x08 技能表, +0x20 专精表, +0x38 全技能)
constexpr size_t kOffItemEquipSkillModifiers = 0x1528;  // mem::map<MsvcString, ItemSkillModifierInfo>
constexpr size_t kOffItemEquipAscendantPtr   = 0x1568;  // AscendantBonus*
constexpr size_t kOffGameEngineClassInfoMap  = 0x1B48;  // std::map<int, ItemClassDisplayInfo> head*
constexpr size_t kOffRttiClassParent         = 0x10;    // RTTI_ClassInfo* parent

// 虚表槽位偏移常量（主虚表 ??_7<Cls>@GAME@@6BObject@1@@）
constexpr size_t kVtEntityGetRTTI            = 0x000;
constexpr size_t kVtEntityGetCenterOfMass    = 0x108;
constexpr size_t kVtEntityAttach             = 0x168;
constexpr size_t kVtEntitySetVisibility      = 0x1F8;
constexpr size_t kVtEffectAddToWorld         = 0x2F0;
constexpr size_t kVtActorDetach              = 0x3A0;
constexpr size_t kVtItemGetItemType          = 0x550;
constexpr size_t kVtItemGetItemClass         = 0x5B0;
constexpr size_t kVtWeaponIs2HMelee          = 0x690;
constexpr size_t kVtWeaponGetWeaponType      = 0x6B0;

// RTTI 继承链安全判定（无 C++ RTTI 依赖）
inline bool isInstanceOf(const void* obj, const void* targetClassInfo) {
    if (!obj || !targetClassInfo) return false;
    using GetRttiFn = const void* (*)(const void*);
    void* const* vtbl = *reinterpret_cast<void* const* const*>(obj);
    if (!vtbl) return false;
    auto getRtti = reinterpret_cast<GetRttiFn>(vtbl[kVtEntityGetRTTI / 8]);
    const void* cur = getRtti ? getRtti(obj) : nullptr;
    for (int depth = 0; cur && depth < 32; ++depth) {
        if (cur == targetClassInfo) return true;
        cur = *reinterpret_cast<const void* const*>(
            reinterpret_cast<const uint8_t*>(cur) + kOffRttiClassParent);
    }
    return false;
}

}  // namespace game
}  // namespace gdsf
