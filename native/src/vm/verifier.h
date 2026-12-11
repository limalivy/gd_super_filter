#pragma once
// .sfbin v2 二进制加载与静态字节码校验器（纯 C++17，无平台头依赖）

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "vm/sfbin_format.h"

namespace gdsf {
namespace vm {

struct RecordSetData {
    std::vector<uint64_t> hashes;      // 单调非降排序，用于二分查找
    std::vector<uint32_t> strOffsets;  // 对应 stringPool 偏移，防哈希碰撞二次精确比对
};

struct ExtImportData {
    std::string providerId;
    std::string fnName;
    uint8_t     returnType = 0;  // GdsfExtValType
    uint8_t     argc = 0;
    uint8_t     argTypes[kMaxExtArgs] = {};
};

struct PrecisionDispatchEntry {
    uint64_t baseRecordHash = 0;
    uint32_t baseStrOff     = 0;
    uint32_t entryPc        = 0;
    uint32_t endPc          = 0;
    uint16_t ruleIdx        = 0;
    uint32_t nextSameHash   = 0xFFFFFFFFu;
};

struct LambdaSliceEntry {
    uint32_t startPc    = 0;
    uint32_t endPc      = 0;
    uint8_t  returnKind = 0;
};

struct CompiledProgram {
    uint64_t versionId = 0;      // 热重载自增版本号
    VisibilityAction fallbackMode = VisibilityAction::VANILLA;
    uint8_t  maxStackDepth = 0;
    uint32_t ruleCount = 0;
    uint64_t requiredCapsMask = 0;
    uint32_t generalEntryPc = 0;
    uint32_t generalEndPc = 0;

    std::vector<char>                    stringPool;
    std::vector<RecordSetData>           recordSets;
    std::vector<ExtImportData>           extImports;
    std::vector<PrecisionDispatchEntry>  precisionEntries;
    std::unordered_map<uint64_t, uint32_t> precisionHashHead;  // O(1) 精准底材直达表
    std::vector<LambdaSliceEntry>        lambdas;              // 受限无环聚合公式子切片表
    std::vector<uint8_t>                 bytecode;

    const char* getString(uint32_t offset) const {
        if (offset >= stringPool.size()) return "";
        return stringPool.data() + offset;
    }

    bool matchRecordSet(uint16_t setIdx, std::string_view normalizedPath, uint64_t hash) const;

    // 严格 O(1) 查找精准规则入口（带完整路径防碰撞精确比对）
    const PrecisionDispatchEntry* findPrecisionEntry(std::string_view normalizedBasePath) const;
};

struct VerifyResult {
    bool ok = false;
    std::string error;
    std::shared_ptr<const CompiledProgram> program;
};

// 解析并静态校验原始 .sfbin v2 字节流：
// - 校验 magic / version / CRC32 / 段边界
// - 校验字符串池以 \0 结尾
// - 校验 RecordSet 哈希有序且偏移合法
// - 校验 PrecisionTable 底材哈希唯一、入口对齐指令边界且分段互不越界
// - 校验每条指令合法、跳转严格向前且落在所属段边界内、栈深不越界（0..64）
VerifyResult verifyAndLoadSfbin(const uint8_t* data, size_t size, uint64_t versionId = 1);

}  // namespace vm
}  // namespace gdsf
