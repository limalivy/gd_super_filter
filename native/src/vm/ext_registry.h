#pragma once
// 开放式自描述外部 Provider 注册表（纯 C++17，线程安全）
// - 统一单版本自描述 ABI (GdsfProviderDesc，v3)：同时涵盖标量函数、只读装备集合与 UI 元数据
// - 将 CompiledProgram 的 ExtImportSection 链接为 O(1) 下标调用表 ResolvedExtTable
// - 支持汇总全部 Provider 的 getStateVersion() 驱动评估缓存实时失效
// - 支持连续错误熔断保护与全量自描述 JSON 导出

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "gdsf_ext_abi.h"
#include "vm/verifier.h"

namespace gdsf {
namespace vm {

constexpr uint32_t kExtMaxConsecutiveErrors = 16;

struct ResolvedExtSlot {
    std::string         providerId;
    std::string         fnName;
    bool                providerRegistered = false;
    GdsfExtFn           fn = nullptr;
    GdsfExtCollectionFn collectionFn = nullptr;
    void*               userData = nullptr;
    uint32_t            returnType = GDSF_VAL_UNKNOWN;
    uint32_t            argc = 0;
    uint32_t            argTypes[kMaxExtArgs] = {};
    std::shared_ptr<std::atomic<uint32_t>> consecutiveErrors;
    std::shared_ptr<std::atomic<bool>>     tripped;
};

struct ResolvedExtTable {
    uint64_t registryEpoch = 0;
    std::vector<ResolvedExtSlot> slots;
};

class ExtRegistry {
public:
    // 注册一个自描述 Provider (标量 + 集合)：
    // - 返回 0 成功（新注册或同一实现幂等刷新）
    // - 返回 1 冲突拒绝（已有其他不同实现占用了同一 providerId，先到先得）
    // - 返回负数表示描述结构非法
    int32_t registerProvider(const GdsfProviderDesc* provider);

    // 按 providerId 注销
    void unregisterProvider(const char* providerId);

    // 供外部查询当前已注册 Provider ID 列表及可读摘要（含实现显示名与版本）
    std::vector<std::string> listProviders() const;
    std::vector<std::string> listProviderSummaries() const;

    bool hasProvider(const std::string& providerId) const;

    // 序列化全部已注册 Provider 的自描述清单 JSON 数组（供桌面端与运行期快照同步）
    std::string serializeAllProvidersJson() const;

    // 每次注册/注销自增，供主循环判断是否需要重新链接 ResolvedExtTable
    uint64_t registryEpoch() const { return epoch_.load(std::memory_order_acquire); }

    // 按 CompiledProgram 的 ExtImportSection 生成 O(1) 链接表
    std::shared_ptr<const ResolvedExtTable> resolveFor(const CompiledProgram& program) const;

    // 汇总全部已注册且未熔断 Provider 的 getStateVersion()，用于评估缓存实时失效
    uint64_t computeCombinedStateHash() const;

private:
    struct RegisteredFn {
        std::string name;
        uint32_t    returnType = GDSF_VAL_UNKNOWN;
        uint32_t    argc = 0;
        uint32_t    argTypes[kMaxExtArgs] = {};
        GdsfExtFn   fn = nullptr;
        void*       userData = nullptr;
    };

    struct RegisteredCollection {
        std::string         name;
        uint32_t            argc = 0;
        uint32_t            argTypes[kMaxExtArgs] = {};
        GdsfExtCollectionFn iterateFn = nullptr;
        void*               userData = nullptr;
    };

    struct RegisteredProvider {
        std::string providerId;
        std::string displayName;
        std::string version;
        std::string manifestJson;
        uint64_t (*getStateVersion)(void*) = nullptr;
        void* userData = nullptr;
        std::vector<RegisteredFn> functions;
        std::vector<RegisteredCollection> collections;
        std::shared_ptr<std::atomic<uint32_t>> consecutiveErrors;
        std::shared_ptr<std::atomic<bool>>     tripped;
    };

    mutable std::mutex mu_;
    std::unordered_map<std::string, RegisteredProvider> providers_;
    std::atomic<uint64_t> epoch_{1};
};

}  // namespace vm
}  // namespace gdsf
