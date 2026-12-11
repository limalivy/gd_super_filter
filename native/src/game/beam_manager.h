#pragma once
// 安全的光柱 EffectEntity 管理器：
// 复用原版 Item::CreateBeamLoop / CreateBeamEnd 构造正确的 WorldCoords 与 Attach 流程，
// 销毁时统一通过 Actor::Detach + ObjectManager::DestroyObjectEx 回收，零手写坐标 ABI 风险。

#include <cstdint>
#include <unordered_map>

#include "vm/sfbin_format.h"

namespace gdsf {
namespace game {

class BeamManager {
public:
    // 将 BeamStyle 映射到游戏内置光柱分类 ID（3=Epic, 4=Legendary, 16=DoubleRare, 17=MIDoubleRare; -1=无）
    static int32_t classificationForStyle(vm::BeamStyle style);

    // 卸载并销毁当前挂载在 Item+0xB78 的光柱
    void destroyBeamOnItem(void* item);

    // 跟踪与查询已应用的样式
    void noteAppliedStyle(uint32_t objectId, vm::BeamStyle style);
    void forgetItem(uint32_t objectId);
    void clearTracking();
    bool getAppliedStyle(uint32_t objectId, vm::BeamStyle& outStyle) const;

private:
    std::unordered_map<uint32_t, vm::BeamStyle> activeStyles_;
};

}  // namespace game
}  // namespace gdsf
