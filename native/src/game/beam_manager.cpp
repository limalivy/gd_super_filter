#include "game/beam_manager.h"

#include "game/abi.h"
#include "game/game_enum_bridge.h"
#include "game/symbols.h"

namespace gdsf {
namespace game {

int32_t BeamManager::classificationForStyle(vm::BeamStyle style) {
    switch (style) {
        case vm::BeamStyle::EPIC:                  return gdsfQualityToGameClass(gdsf_quality::kEpic);
        case vm::BeamStyle::LEGENDARY:             return gdsfQualityToGameClass(gdsf_quality::kLegendary);
        case vm::BeamStyle::DOUBLE_RARE:           return gdsfQualityToGameClass(gdsf_quality::kDoubleRare);
        case vm::BeamStyle::MI_DOUBLE_RARE:        return gdsfQualityToGameClass(gdsf_quality::kMiDoubleRare);
        case vm::BeamStyle::ASCENDANT_DOUBLE_RARE: return gdsfQualityToGameClass(gdsf_quality::kMiDoubleRare);
        default: return -1;
    }
}

void BeamManager::destroyBeamOnItem(void* item) {
    if (!item) return;
    const auto& a = api();
    auto* beamSlot = reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(item) + kOffItemBeamLoop);
    void* existing = *beamSlot;
    if (!existing) return;

    // 1) Actor::Detach(existing) via Item vtable +0x3A0
    using DetachFn = void (*)(void*, void*);
    void* const* vt = *reinterpret_cast<void* const* const*>(item);
    if (vt && vt[kVtActorDetach / 8]) {
        reinterpret_cast<DetachFn>(vt[kVtActorDetach / 8])(item, existing);
    }

    // 2) ObjectManager::DestroyObjectEx(om, existing, nullptr, 0)
    if (a.getObjectManager && a.destroyObjectEx) {
        void* om = a.getObjectManager();
        if (om) a.destroyObjectEx(om, existing, nullptr, 0);
    }
    *beamSlot = nullptr;
}

void BeamManager::noteAppliedStyle(uint32_t objectId, vm::BeamStyle style) {
    if (objectId != 0) activeStyles_[objectId] = style;
}

void BeamManager::forgetItem(uint32_t objectId) {
    activeStyles_.erase(objectId);
}

void BeamManager::clearTracking() {
    activeStyles_.clear();
}

bool BeamManager::getAppliedStyle(uint32_t objectId, vm::BeamStyle& outStyle) const {
    auto it = activeStyles_.find(objectId);
    if (it == activeStyles_.end()) return false;
    outStyle = it->second;
    return true;
}

}  // namespace game
}  // namespace gdsf
