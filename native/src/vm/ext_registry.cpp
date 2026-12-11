#include "vm/ext_registry.h"

#include <algorithm>
#include <cstring>

#include "vm/runtime_schema.h"

namespace gdsf {
namespace vm {
namespace {

bool isNumericAbiType(uint32_t t) {
    return t == GDSF_VAL_INT32 || t == GDSF_VAL_FLOAT32 || t == GDSF_VAL_FLOAT64;
}

bool typesCompatible(uint32_t importType, uint32_t registeredType) {
    if (importType == registeredType) return true;
    return isNumericAbiType(importType) && isNumericAbiType(registeredType);
}

bool isValidScalarArgType(uint32_t t) {
    return t == GDSF_VAL_BOOL || t == GDSF_VAL_INT32 || t == GDSF_VAL_FLOAT32 ||
           t == GDSF_VAL_STRING || t == GDSF_VAL_FLOAT64;
}

}  // namespace

int32_t ExtRegistry::registerProvider(const GdsfProviderDesc* provider) {
    if (!provider) return -1;
    if (provider->structSize < sizeof(GdsfProviderDesc)) return -2;
    if (provider->abiVersion != GDSF_EXT_ABI_VERSION) return -3;
    if (!provider->providerId || provider->providerId[0] == '\0') return -4;
    if (provider->functionCount > 0 && !provider->functions) return -5;
    if (provider->collectionCount > 0 && !provider->collections) return -7;

    RegisteredProvider rp;
    rp.providerId = provider->providerId;
    rp.displayName = (provider->displayName && provider->displayName[0]) ? provider->displayName : provider->providerId;
    rp.version = (provider->version && provider->version[0]) ? provider->version : "1.0.0";
    rp.manifestJson = serializeProviderDescToJson(*provider);
    rp.getStateVersion = provider->getStateVersion;
    rp.userData = provider->userData;
    rp.consecutiveErrors = std::make_shared<std::atomic<uint32_t>>(0);
    rp.tripped = std::make_shared<std::atomic<bool>>(false);
    rp.functions.reserve(provider->functionCount);
    rp.collections.reserve(provider->collectionCount);

    for (uint32_t i = 0; i < provider->functionCount; ++i) {
        const auto& fd = provider->functions[i];
        if (!fd.name || fd.name[0] == '\0' || !fd.fn || fd.argc > kMaxExtArgs ||
            fd.returnType == GDSF_VAL_COLLECTION || !isValidScalarArgType(fd.returnType)) {
            return -6;
        }
        if (fd.argc > 0 && !fd.args) return -6;
        RegisteredFn rf;
        rf.name = fd.name;
        rf.returnType = fd.returnType;
        rf.argc = fd.argc;
        for (uint32_t a = 0; a < fd.argc; ++a) {
            if (!isValidScalarArgType(fd.args[a].type)) return -6;
            rf.argTypes[a] = fd.args[a].type;
        }
        rf.fn = fd.fn;
        rf.userData = fd.userData ? fd.userData : provider->userData;
        rp.functions.push_back(std::move(rf));
    }

    for (uint32_t i = 0; i < provider->collectionCount; ++i) {
        const auto& cd = provider->collections[i];
        if (!cd.name || cd.name[0] == '\0' || !cd.iterateFn || cd.argc > kMaxExtArgs) {
            return -8;
        }
        if (cd.argc > 0 && !cd.args) return -8;
        RegisteredCollection rc;
        rc.name = cd.name;
        rc.argc = cd.argc;
        for (uint32_t a = 0; a < cd.argc; ++a) {
            if (!isValidScalarArgType(cd.args[a].type)) return -8;
            rc.argTypes[a] = cd.args[a].type;
        }
        rc.iterateFn = cd.iterateFn;
        rc.userData = cd.userData ? cd.userData : provider->userData;
        rp.collections.push_back(std::move(rc));
    }

    std::lock_guard<std::mutex> lk(mu_);
    auto existing = providers_.find(rp.providerId);
    if (existing != providers_.end() &&
        !existing->second.tripped->load(std::memory_order_acquire) &&
        existing->second.displayName != rp.displayName) {
        // 先到先得保护：防止两个不同的仓库实现互相静默覆盖同一标准契约 providerId
        return 1;
    }
    providers_[rp.providerId] = std::move(rp);
    epoch_.fetch_add(1, std::memory_order_release);
    return 0;
}

void ExtRegistry::unregisterProvider(const char* providerId) {
    if (!providerId || providerId[0] == '\0') return;
    std::lock_guard<std::mutex> lk(mu_);
    if (providers_.erase(providerId) > 0) {
        epoch_.fetch_add(1, std::memory_order_release);
    }
}

std::vector<std::string> ExtRegistry::listProviders() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> out;
    out.reserve(providers_.size());
    for (const auto& kv : providers_) out.push_back(kv.first);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> ExtRegistry::listProviderSummaries() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::pair<std::string, std::string>> rows;
    rows.reserve(providers_.size());
    for (const auto& kv : providers_) {
        const auto& rp = kv.second;
        std::string label = rp.providerId + " ← " + rp.displayName + " v" + rp.version;
        rows.emplace_back(rp.providerId, std::move(label));
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::string> out;
    out.reserve(rows.size());
    for (auto& r : rows) out.push_back(std::move(r.second));
    return out;
}

bool ExtRegistry::hasProvider(const std::string& providerId) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = providers_.find(providerId);
    return it != providers_.end() && !it->second.tripped->load(std::memory_order_acquire);
}

std::string ExtRegistry::serializeAllProvidersJson() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<const RegisteredProvider*> list;
    list.reserve(providers_.size());
    for (const auto& kv : providers_) list.push_back(&kv.second);
    std::sort(list.begin(), list.end(), [](const RegisteredProvider* a, const RegisteredProvider* b) {
        return a->providerId < b->providerId;
    });
    std::string out = "[";
    for (size_t i = 0; i < list.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += list[i]->manifestJson;
    }
    out.push_back(']');
    return out;
}

std::shared_ptr<const ResolvedExtTable> ExtRegistry::resolveFor(const CompiledProgram& program) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto table = std::make_shared<ResolvedExtTable>();
    table->registryEpoch = epoch_.load(std::memory_order_acquire);
    table->slots.resize(program.extImports.size());

    for (size_t i = 0; i < program.extImports.size(); ++i) {
        const auto& imp = program.extImports[i];
        auto& slot = table->slots[i];
        slot.providerId = imp.providerId;
        slot.fnName = imp.fnName;
        slot.returnType = imp.returnType;
        slot.argc = imp.argc;
        for (uint32_t a = 0; a < imp.argc; ++a) slot.argTypes[a] = imp.argTypes[a];

        auto pit = providers_.find(imp.providerId);
        if (pit == providers_.end()) continue;
        const auto& rp = pit->second;
        slot.providerRegistered = true;

        if (imp.fnName == "__ready__") {
            slot.consecutiveErrors = rp.consecutiveErrors;
            slot.tripped = rp.tripped;
            continue;
        }

        if (imp.returnType == GDSF_VAL_COLLECTION) {
            for (const auto& rc : rp.collections) {
                if (rc.name != imp.fnName || rc.argc != imp.argc) continue;
                bool argsOk = true;
                for (uint32_t a = 0; a < imp.argc; ++a) {
                    if (!typesCompatible(imp.argTypes[a], rc.argTypes[a])) {
                        argsOk = false;
                        break;
                    }
                }
                if (argsOk) {
                    slot.collectionFn = rc.iterateFn;
                    slot.userData = rc.userData;
                    for (uint32_t a = 0; a < rc.argc; ++a) slot.argTypes[a] = rc.argTypes[a];
                    slot.consecutiveErrors = rp.consecutiveErrors;
                    slot.tripped = rp.tripped;
                    break;
                }
            }
            continue;
        }

        for (const auto& rf : rp.functions) {
            if (rf.name != imp.fnName) continue;
            if (rf.argc != imp.argc || !typesCompatible(imp.returnType, rf.returnType)) continue;
            bool argsOk = true;
            for (uint32_t a = 0; a < imp.argc; ++a) {
                if (!typesCompatible(imp.argTypes[a], rf.argTypes[a])) {
                    argsOk = false;
                    break;
                }
            }
            if (argsOk) {
                slot.fn = rf.fn;
                slot.userData = rf.userData;
                slot.returnType = rf.returnType;
                for (uint32_t a = 0; a < rf.argc; ++a) slot.argTypes[a] = rf.argTypes[a];
                slot.consecutiveErrors = rp.consecutiveErrors;
                slot.tripped = rp.tripped;
                break;
            }
        }
    }
    return table;
}

uint64_t ExtRegistry::computeCombinedStateHash() const {
    std::lock_guard<std::mutex> lk(mu_);
    uint64_t h = epoch_.load(std::memory_order_acquire) * 0x9E3779B97F4A7C15ULL;
    for (const auto& kv : providers_) {
        const auto& rp = kv.second;
        if (rp.tripped->load(std::memory_order_acquire)) continue;
        if (!rp.getStateVersion) continue;
        const uint64_t v = rp.getStateVersion(rp.userData);
        h ^= (fnv1a64(rp.providerId) ^ (v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2)));
    }
    return h;
}

}  // namespace vm
}  // namespace gdsf
