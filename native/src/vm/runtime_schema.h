#pragma once
// Grim Dawn Super Filter (GDSF) - 运行库权威单一数据源 (Single Source of Truth)
// 纯 C++17，零 Windows/UI/Hook 依赖。
//
// 职责：
// 1. 统一定义目标游戏版本与 Game.dll / Engine.dll 模块指纹（供 symbols.cpp 与导出 Schema 共用）；
// 2. 统一定义全部虚拟 item Map 属性描述符（供 prop_table.cpp 与桌面端 .gdsf / Blockly 共用）；
// 3. 统一定义全部游戏枚举、动作选项与 VM 能力边界；
// 4. 序列化权威运行时 Schema JSON 与外部 Provider 自描述 JSON。

#include <cstdint>
#include <string>
#include <vector>

#include "gdsf_ext_abi.h"

namespace gdsf {
namespace vm {

// ---- 1. 目标游戏版本指纹（与 symbols.cpp / game-version.json 强一致）----

struct TargetGameModule {
    const char* name;
    uint64_t    fileSize;
    uint32_t    peTimestamp;
};

constexpr uint32_t kRuntimeSchemaVersion = 1;
constexpr const char* kTargetGameVersion = "1.3.1.2";
constexpr const char* kTargetGameArch    = "x64";
constexpr uint64_t kTargetSteamBuildId   = 26655545ULL;
constexpr const char* kRecommendedProxy       = "dinput8.dll";
constexpr const char* kRecommendedProxyMarker = "GDSF_DINPUT8_PROXY_V1";

constexpr TargetGameModule kTargetGameModules[] = {
    {"Game.dll",   11383296ULL, 0x6AF774A6u},
    {"Engine.dll",  4486656ULL, 0x6AF7742Eu},
};
constexpr size_t kTargetGameModuleCount = sizeof(kTargetGameModules) / sizeof(kTargetGameModules[0]);

// ---- 2. 虚拟 item Map 权威属性描述符 ----

enum class PropBindingKind : uint8_t {
    ITEM_CLASS  = 0,
    DROP_CLASS  = 1,
    ITEM_TYPE   = 2,
    WEAPON_TYPE = 3,
    ITEM_LEVEL  = 4,
    REQ_LEVEL   = 5,
    FLAG        = 6,
    CHAR_STAT   = 7,
    COMBAT_STAT = 8,
    SKILL_STAT  = 9,
    SHIELD_STAT = 10,
    PET_CHAR    = 11,
    PET_COMBAT  = 12,
    CONVERSION  = 13,
    ALL_SKILLS  = 14,
    RACIAL_DMG  = 15,
};

struct PropDescriptor {
    std::string     key;         // 规范 .gdsf 键，如 "res.fire"、"oa"、"pet.dmg_all"
    std::string     valueType;   // "number" | "bool" | "string"
    PropBindingKind binding;
    uint32_t        a = 0;
    uint32_t        b = 0;
    uint32_t        c = 0;
    std::string     labelZh;
    std::string     labelEn;
    std::string     group;       // meta | flag | player | resist | damage | shield | pet | conversion | skill
    std::string     enumRef;     // 若关联枚举表，填写枚举名（如 "quality"、"flag"）
};

// 返回全局唯一的权威内置属性表（prop_table.cpp 与 Schema JSON 共同消费此表）
const std::vector<PropDescriptor>& getBuiltinPropDescriptors();

// 返回缓存好的完整运行库权威 Schema JSON（UTF-8）
const std::string& getRuntimeSchemaJson();

// 将外部 Provider 自描述结构序列化为标准 UTF-8 JSON 对象
std::string serializeProviderDescToJson(const GdsfProviderDesc& desc);

// JSON 字符串转义辅助（纯 C++17）
std::string jsonEscapeUtf8(const char* s);

// 单源枚举查询（从 getRuntimeSchemaJson() 权威枚举表构建，绝不双写）
struct SchemaEnumItem {
    int32_t     id = 0;
    std::string labelZh;
    std::string labelEn;
    std::string keyword;
};

const std::vector<SchemaEnumItem>& getSchemaIntEnum(const char* enumName);
int32_t findSchemaEnumIdByKeyword(const char* enumName, const std::string& keyword);
std::string getSchemaEnumKeyword(const char* enumName, int32_t id);
bool isValidSchemaEnumId(const char* enumName, int32_t id);
bool resolveExprEnumKeyword(const std::string& keyword, int32_t& outCanonicalId);

}  // namespace vm
}  // namespace gdsf
