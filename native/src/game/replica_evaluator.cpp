#include "game/replica_evaluator.h"

#include <cstring>
#include <memory>

#include "app/logger.h"
#include "game/item_inspector.h"
#include "game/symbols.h"

namespace gdsf {
namespace game {
namespace {

inline void mixBytes(uint64_t& h, const void* data, size_t len, uint64_t prime) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= prime;
    }
}

inline void mixCStr(uint64_t& h1, uint64_t& h2, const char* s) {
    const char sep = 0x1F;
    if (s && s[0] != '\0') {
        const size_t n = std::strlen(s);
        mixBytes(h1, s, n, 1099511628211ULL);
        mixBytes(h2, s, n, 1099511628287ULL);
    }
    mixBytes(h1, &sep, 1, 1099511628211ULL);
    mixBytes(h2, &sep, 1, 1099511628287ULL);
}

inline void mixU32(uint64_t& h1, uint64_t& h2, uint32_t v) {
    mixBytes(h1, &v, sizeof(v), 1099511628211ULL);
    mixBytes(h2, &v, sizeof(v), 1099511628287ULL);
}

inline uint64_t packStatKey(uint8_t kind, uint32_t a, uint32_t b, uint32_t c) {
    return (static_cast<uint64_t>(kind) << 48) |
           (static_cast<uint64_t>(a & 0xFFFFu) << 32) |
           (static_cast<uint64_t>(b & 0xFFFFu) << 16) |
           static_cast<uint64_t>(c & 0xFFFFu);
}

// 遵循「谁托管、谁回收」原则的 RAII 临时 Item* 句柄
class ScopedTempItem {
public:
    ScopedTempItem() = default;
    explicit ScopedTempItem(void* item) : item_(item) {}
    ~ScopedTempItem() { reset(); }
    ScopedTempItem(const ScopedTempItem&) = delete;
    ScopedTempItem& operator=(const ScopedTempItem&) = delete;

    void* get() const { return item_; }
    explicit operator bool() const { return item_ != nullptr; }

    void reset(void* next = nullptr) {
        if (item_ && item_ != next) {
            const auto& a = api();
            if (a.getObjectManager && a.destroyObjectEx) {
                if (void* om = a.getObjectManager()) {
                    a.destroyObjectEx(om, item_, nullptr, 0);
                    if (a.getNumDeletedObjects && a.destroyPendingObjects &&
                        a.getNumDeletedObjects(om) >= 128) {
                        a.destroyPendingObjects(om, 64);
                    }
                }
            }
        }
        item_ = next;
    }

private:
    void* item_ = nullptr;
};

}  // namespace

void buildItemReplicaFromAbi(const GdsfItemReplicaV1& src, ItemReplicaInfo& dst) {
    initEmptyReplica(dst);
    dst.id = 0;
    dst.stackSize = 1;
    dst.seed = src.seed;
    dst.relicSeed = src.relicSeed;
    dst.enchantmentLevel = src.enchantmentLevel;
    dst.enchantmentSeed = src.enchantmentSeed;
    dst.var1 = src.var1;
    dst.seedRerolls = src.seedRerolls;
    dst.affixRerolls = src.affixRerolls;
    dst.unknownFoa1 = src.unknownFoa1;
    dst.unknownFoa2 = src.unknownFoa2;

    writeMsvcString(dst.baseRecord, src.baseRecord);
    writeMsvcString(dst.prefixRecord, src.prefixRecord);
    writeMsvcString(dst.suffixRecord, src.suffixRecord);
    writeMsvcString(dst.modifierRecord, src.modifierRecord);
    writeMsvcString(dst.materiaRecord, src.materiaRecord);
    writeMsvcString(dst.relicBonus, src.relicBonus);
    writeMsvcString(dst.enchantmentRecord, src.enchantmentRecord);
    writeMsvcString(dst.transmuteRecord, src.transmuteRecord);
    writeMsvcString(dst.ascendant1, src.ascendant1);
    writeMsvcString(dst.ascendant2, src.ascendant2);
}

ReplicaKey computeReplicaKey(const GdsfItemReplicaV1& r) {
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 0x9E3779B97F4A7C15ULL;
    mixCStr(h1, h2, r.baseRecord);
    mixCStr(h1, h2, r.prefixRecord);
    mixCStr(h1, h2, r.suffixRecord);
    mixCStr(h1, h2, r.modifierRecord);
    mixCStr(h1, h2, r.materiaRecord);
    mixCStr(h1, h2, r.relicBonus);
    mixCStr(h1, h2, r.enchantmentRecord);
    mixCStr(h1, h2, r.transmuteRecord);
    mixCStr(h1, h2, r.ascendant1);
    mixCStr(h1, h2, r.ascendant2);
    mixU32(h1, h2, r.seed);
    mixU32(h1, h2, r.relicSeed);
    mixU32(h1, h2, r.enchantmentLevel);
    mixU32(h1, h2, r.enchantmentSeed);
    mixU32(h1, h2, r.var1);
    mixU32(h1, h2, r.seedRerolls);
    mixU32(h1, h2, r.affixRerolls);
    mixU32(h1, h2, r.unknownFoa1);
    mixU32(h1, h2, r.unknownFoa2);
    return {h1, h2};
}

void GameReplicaEvaluator::bindPlayerContext(void* player, uint64_t playerStateHash) {
    player_ = player;
    playerStateHash_ = playerStateHash;
}

void GameReplicaEvaluator::clearCache() {
    cache_.clear();
    lruOrder_.clear();
}

GameReplicaEvaluator::CachedEntry& GameReplicaEvaluator::getOrCreateEntry(const ReplicaKey& key) {
    auto it = cache_.find(key);
    if (it != cache_.end()) {
        lruOrder_.splice(lruOrder_.begin(), lruOrder_, it->second.lruIt);
        return it->second.entry;
    }
    if (cache_.size() >= kMaxCachedEntries && !lruOrder_.empty()) {
        const ReplicaKey oldest = lruOrder_.back();
        lruOrder_.pop_back();
        cache_.erase(oldest);
    }
    lruOrder_.push_front(key);
    Slot slot;
    slot.lruIt = lruOrder_.begin();
    auto inserted = cache_.emplace(key, std::move(slot));
    return inserted.first->second.entry;
}

bool GameReplicaEvaluator::withReplicaSource(
    const GdsfItemReplicaV1& replica, SourceCallback cb, void* cbCtx) {
    if (!cb || !replica.baseRecord || replica.baseRecord[0] == '\0') return false;
    const auto& a = api();
    if (!a.createItem || !a.getObjectManager || !a.destroyObjectEx) return false;

    const ReplicaKey key = computeReplicaKey(replica);
    CachedEntry& entry = getOrCreateEntry(key);
    const bool hadAnyCached = entry.hasMeta || !entry.stats.empty();

    // 惰性物化桥接源：命中缓存字段直接返回（0 次 CreateItem）；
    // 仅当访问未缓存字段时在本次调用内最多创建 1 次临时 Item*，离开作用域自动交还 ObjectManager 回收。
    class CachedReplicaDataSource final : public vm::IItemDataSource {
    public:
        CachedReplicaDataSource(
            const GdsfItemReplicaV1& rep,
            CachedEntry& entry,
            void* player,
            uint64_t playerHash,
            uint64_t& matCounter)
            : rep_(rep), entry_(entry), player_(player), playerHash_(playerHash), matCounter_(matCounter) {}

        bool materialized() const { return inspector_ != nullptr; }
        bool failed() const { return createFailed_; }

        int32_t getClassification() override { ensureMeta(); return entry_.classification; }
        int32_t getDropClassification() override { ensureMeta(); return entry_.dropClassification; }
        int32_t getItemType() override { ensureMeta(); return entry_.itemType; }
        int32_t getWeaponType() override { ensureMeta(); return entry_.weaponType; }
        int32_t getItemLevel() override { ensureMeta(); return entry_.itemLevel; }
        int32_t getReqLevel() override { ensureMeta(); return entry_.reqLevel; }

        bool hasFlag(vm::ItemFlag flag) override {
            const size_t idx = static_cast<size_t>(flag);
            if (idx >= 10) return false;
            if (flag == vm::ItemFlag::HAS_MY_MASTERY) {
                if (entry_.hasOwnMasteryFlag && entry_.ownMasteryPlayerHash == playerHash_) {
                    return entry_.flags[idx];
                }
                if (auto* ins = ensureInspector()) {
                    entry_.flags[idx] = ins->hasFlag(flag);
                    entry_.hasOwnMasteryFlag = true;
                    entry_.ownMasteryPlayerHash = playerHash_;
                    return entry_.flags[idx];
                }
                return false;
            }
            ensureMeta();
            return entry_.flags[idx];
        }

        std::string_view getRecordPath(vm::RecordKind kind) override {
            const size_t idx = static_cast<size_t>(kind);
            if (idx >= 5) return {};
            ensureMeta();
            return entry_.records[idx];
        }

        float getCharStat(uint8_t attrType, uint8_t mode) override {
            const uint64_t k = packStatKey(0, attrType, mode, 0);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getCharStat(attrType, mode);
            entry_.stats.emplace(k, v);
            return v;
        }
        float getCombatStat(vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType) override {
            const uint64_t k = packStatKey(1, static_cast<uint32_t>(domain), combatType, dmgType);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getCombatStat(domain, combatType, dmgType);
            entry_.stats.emplace(k, v);
            return v;
        }
        float getSkillStat(uint8_t skillAttrType, uint8_t isMod) override {
            const uint64_t k = packStatKey(2, skillAttrType, isMod, 0);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getSkillStat(skillAttrType, isMod);
            entry_.stats.emplace(k, v);
            return v;
        }
        float getShieldStat(uint8_t field) override {
            const uint64_t k = packStatKey(3, field, 0, 0);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getShieldStat(field);
            entry_.stats.emplace(k, v);
            return v;
        }
        float getPetCharStat(uint8_t attrType, uint8_t mode) override {
            const uint64_t k = packStatKey(4, attrType, mode, 0);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getPetCharStat(attrType, mode);
            entry_.stats.emplace(k, v);
            return v;
        }
        float getPetCombatStat(vm::CombatDomain domain, uint8_t combatType, uint8_t dmgType) override {
            const uint64_t k = packStatKey(5, static_cast<uint32_t>(domain), combatType, dmgType);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getPetCombatStat(domain, combatType, dmgType);
            entry_.stats.emplace(k, v);
            return v;
        }
        float getConversion(uint8_t scope, uint8_t fromType, uint8_t toType) override {
            const uint64_t k = packStatKey(6, scope, fromType, toType);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getConversion(scope, fromType, toType);
            entry_.stats.emplace(k, v);
            return v;
        }
        float getRacialDamage(uint8_t raceId) override {
            const uint64_t k = packStatKey(7, raceId, 0, 0);
            auto it = entry_.stats.find(k);
            if (it != entry_.stats.end()) return it->second;
            auto* ins = ensureInspector();
            if (!ins) return 0.0f;
            const float v = ins->getRacialDamage(raceId);
            entry_.stats.emplace(k, v);
            return v;
        }
        int32_t getAllSkillAugment() override {
            if (entry_.hasAllSkills) return entry_.allSkills;
            if (auto* ins = ensureInspector()) {
                entry_.allSkills = ins->getAllSkillAugment();
                entry_.hasAllSkills = true;
                return entry_.allSkills;
            }
            return 0;
        }
        int32_t getSkillAugmentForSet(
            vm::SkillAugmentMode mode, const vm::CompiledProgram& prog, uint16_t setIdx) override {
            // 技能/专精集合绑定依赖当前编译程序集合表，按 (programVersion, mode, setIdx) 缓存不可跨程序复用，直接物化读取
            if (auto* ins = ensureInspector()) {
                return ins->getSkillAugmentForSet(mode, prog, setIdx);
            }
            return 0;
        }
        void fillItemView(GdsfItemViewV1& outView) override {
            ensureMeta();
            std::memset(&outView, 0, sizeof(outView));
            outView.structSize = sizeof(GdsfItemViewV1);
            outView.classification = entry_.classification;
            outView.dropClassification = entry_.dropClassification;
            outView.itemLevel = entry_.itemLevel;
            outView.reqLevel = entry_.reqLevel;
            outView.itemType = entry_.itemType;
            outView.weaponType = entry_.weaponType;
            outView.isHardcore = rep_.isHardcore;
            outView.isMI = entry_.flags[static_cast<size_t>(vm::ItemFlag::IS_MI)] ? 1 : 0;
            outView.isSet = entry_.flags[static_cast<size_t>(vm::ItemFlag::IS_SET)] ? 1 : 0;
            outView.isAscended = entry_.flags[static_cast<size_t>(vm::ItemFlag::IS_ASCENDED)] ? 1 : 0;
            outView.baseRecord = entry_.records[0].c_str();
            outView.prefixRecord = entry_.records[1].c_str();
            outView.suffixRecord = entry_.records[2].c_str();
            outView.setRecord = entry_.records[3].c_str();
            outView.modName = "";
        }

    private:
        GameItemInspector* ensureInspector() {
            if (inspector_) return inspector_.get();
            if (createFailed_) return nullptr;
            const auto& a = api();
            if (!a.createItem) {
                createFailed_ = true;
                return nullptr;
            }
            ItemReplicaInfo nativeRep{};
            buildItemReplicaFromAbi(rep_, nativeRep);
            void* rawItem = a.createItem(&nativeRep);
            freeReplica(nativeRep);
            if (!rawItem) {
                createFailed_ = true;
                return nullptr;
            }
            tempItem_.reset(rawItem);
            inspector_ = std::make_unique<GameItemInspector>(tempItem_.get(), player_);
            ++matCounter_;
            return inspector_.get();
        }

        void ensureMeta() {
            if (entry_.hasMeta) return;
            auto* ins = ensureInspector();
            if (!ins) return;
            entry_.classification = ins->getClassification();
            entry_.dropClassification = ins->getDropClassification();
            entry_.itemType = ins->getItemType();
            entry_.weaponType = ins->getWeaponType();
            entry_.itemLevel = ins->getItemLevel();
            entry_.reqLevel = ins->getReqLevel();
            for (size_t i = 0; i < 10; ++i) {
                const auto fl = static_cast<vm::ItemFlag>(i);
                if (fl == vm::ItemFlag::HAS_MY_MASTERY) continue;
                entry_.flags[i] = ins->hasFlag(fl);
            }
            for (size_t i = 0; i < 5; ++i) {
                entry_.records[i] = std::string(ins->getRecordPath(static_cast<vm::RecordKind>(i)));
            }
            entry_.hasMeta = true;
        }

        const GdsfItemReplicaV1& rep_;
        CachedEntry& entry_;
        void* player_ = nullptr;
        uint64_t playerHash_ = 0;
        uint64_t& matCounter_;
        ScopedTempItem tempItem_;
        std::unique_ptr<GameItemInspector> inspector_;
        bool createFailed_ = false;
    };

    CachedReplicaDataSource src(replica, entry, player_, playerStateHash_, materializations_);
    cb(src, cbCtx);
    if (src.failed()) return false;
    if (hadAnyCached && !src.materialized()) ++cacheHits_;
    return true;
}

}  // namespace game
}  // namespace gdsf
