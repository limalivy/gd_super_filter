#pragma once
// 按 (objectId, programVersion, extStateHash) 缓存地面物品评估结果（纯 C++17）

#include <cstdint>
#include <unordered_map>

#include "vm/sfbin_format.h"

namespace gdsf {
namespace vm {

class EvalCache {
public:
    static constexpr size_t kMaxEntries = 8192;

    void syncVersions(uint64_t programVersion, uint64_t extStateHash) {
        if (programVersion != programVersion_ || extStateHash != extStateHash_) {
            entries_.clear();
            programVersion_ = programVersion;
            extStateHash_ = extStateHash;
        }
    }

    bool lookup(uint32_t objectId, FilterDecision& out) const {
        auto it = entries_.find(objectId);
        if (it == entries_.end()) return false;
        out = it->second;
        return true;
    }

    void store(uint32_t objectId, const FilterDecision& decision) {
        if (entries_.size() >= kMaxEntries) {
            entries_.clear();
        }
        entries_[objectId] = decision;
    }

    void erase(uint32_t objectId) {
        entries_.erase(objectId);
    }

    void clear() {
        entries_.clear();
    }

    size_t size() const { return entries_.size(); }

private:
    uint64_t programVersion_ = 0;
    uint64_t extStateHash_ = 0;
    std::unordered_map<uint32_t, FilterDecision> entries_;
};

}  // namespace vm
}  // namespace gdsf
