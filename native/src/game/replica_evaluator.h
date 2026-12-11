#pragma once
// 外部仓库装备 Replica 统一物化求值与 LRU 属性缓存引擎
// - 遵循「谁托管、谁回收」：临时 Item* 仅在单次求值按需创建，离域前立即通过 ObjectManager::DestroyObjectEx 交还引擎回收；
// - 通过按需字段缓存 + 128-bit Replica 内容指纹 LRU 缓存，热评估完全跳过 CreateItem（< 1 μs）。

#include <cstdint>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>

#include "game/abi.h"
#include "gdsf_ext_abi.h"
#include "vm/vm.h"

namespace gdsf {
namespace game {

// 纯数据转换辅助：将外部纯 C 副本 GdsfItemReplicaV1 构造为游戏 ItemReplicaInfo（调用方须用 freeReplica 释放）
void buildItemReplicaFromAbi(const GdsfItemReplicaV1& src, ItemReplicaInfo& dst);

// 计算 GdsfItemReplicaV1 的 128-bit 内容指纹（用于跨会话稳定的缓存键）
struct ReplicaKey {
    uint64_t lo = 0;
    uint64_t hi = 0;
    bool operator==(const ReplicaKey& o) const { return lo == o.lo && hi == o.hi; }
};

struct ReplicaKeyHash {
    size_t operator()(const ReplicaKey& k) const noexcept {
        return static_cast<size_t>(k.lo ^ (k.hi * 0x9E3779B97F4A7C15ULL));
    }
};

ReplicaKey computeReplicaKey(const GdsfItemReplicaV1& r);

class GameReplicaEvaluator final : public vm::IReplicaEvaluator {
public:
    static constexpr size_t kMaxCachedEntries = 4096;

    GameReplicaEvaluator() = default;

    // 绑定当前主线程角色上下文（仅在单次 evaluateItem 期间有效）
    void bindPlayerContext(void* player, uint64_t playerStateHash);
    void clearCache();

    bool withReplicaSource(const GdsfItemReplicaV1& replica, SourceCallback cb, void* cbCtx) override;

    uint64_t cacheHits() const { return cacheHits_; }
    uint64_t materializations() const { return materializations_; }

private:
    struct CachedEntry {
        bool hasMeta = false;
        int32_t classification = 0;
        int32_t dropClassification = 0;
        int32_t itemType = 0;
        int32_t weaponType = 0;
        int32_t itemLevel = 0;
        int32_t reqLevel = 0;
        bool flags[10] = {};
        uint64_t ownMasteryPlayerHash = 0;
        bool hasOwnMasteryFlag = false;
        std::string records[5];
        bool hasAllSkills = false;
        int32_t allSkills = 0;
        // 按需缓存的数值查询结果（key 由 domain/attr/mode 打包）
        std::unordered_map<uint64_t, float> stats;
    };

    CachedEntry& getOrCreateEntry(const ReplicaKey& key);

    void* player_ = nullptr;
    uint64_t playerStateHash_ = 0;

    std::list<ReplicaKey> lruOrder_;
    struct Slot {
        CachedEntry entry;
        std::list<ReplicaKey>::iterator lruIt;
    };
    std::unordered_map<ReplicaKey, Slot, ReplicaKeyHash> cache_;

    uint64_t cacheHits_ = 0;
    uint64_t materializations_ = 0;
};

}  // namespace game
}  // namespace gdsf
