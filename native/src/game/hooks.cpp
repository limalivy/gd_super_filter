#include "game/hooks.h"

#include <cstring>

#include "MinHook.h"
#include "app/logger.h"
#include "app/runtime.h"
#include "game/abi.h"
#include "game/game_enum_bridge.h"
#include "game/symbols.h"

namespace gdsf {
namespace hooks {
namespace {

using UpdateFn           = void (*)(void*, int);
using PassLootFilterFn   = bool (*)(const void*, int);
using CreateBeamLoopFn   = void (*)(void*);
using CreateBeamEndFn    = void (*)(void*);
using ToggleLootBeamFn   = void (*)(void*, bool);
using AppendDetailMapFn  = void (*)(void*, void*);
using OnPickupFn         = void (*)(void*, void*);
using PlayDropSoundFn    = void (*)(void*);
using RenderRectFn       = void (*)(void*, const game::GameRect*, const game::GameRect*, const void*, const game::GameColor*);
using RenderStyledRectFn = void (*)(void*, const game::GameRect*, const game::GameRect*, const void*, const void*, const game::GameColor*, float);

UpdateFn           o_update = nullptr;
PassLootFilterFn   o_passLootFilter = nullptr;
CreateBeamLoopFn   o_createBeamLoop = nullptr;
CreateBeamEndFn    o_createBeamEnd = nullptr;
ToggleLootBeamFn   o_toggleLootBeam = nullptr;
AppendDetailMapFn  o_appendDetailMap = nullptr;
OnPickupFn         o_onPickup = nullptr;
PlayDropSoundFn    o_playDropSound = nullptr;
RenderRectFn       o_renderRect = nullptr;
RenderStyledRectFn o_renderStyledRect = nullptr;

// 避免 Hook 内部二次递归
thread_local bool t_inHookOverride = false;

// RAII 临时切换物品的 4 个分类字段，复用游戏原生光柱/小地图查表逻辑，析构时无条件恢复
struct ScopedItemClassOverride {
    int32_t* pEff = nullptr;
    int32_t* pBase = nullptr;
    int32_t* pPre = nullptr;
    int32_t* pSuf = nullptr;
    int32_t  savedEff = 0, savedBase = 0, savedPre = 0, savedSuf = 0;

    ScopedItemClassOverride(void* item, int32_t targetCls) {
        auto* raw = reinterpret_cast<uint8_t*>(item);
        pEff  = reinterpret_cast<int32_t*>(raw + game::kOffItemClassEffective);
        pBase = reinterpret_cast<int32_t*>(raw + game::kOffItemClassBase);
        pPre  = reinterpret_cast<int32_t*>(raw + game::kOffItemPrefixClass);
        pSuf  = reinterpret_cast<int32_t*>(raw + game::kOffItemSuffixClass);

        savedEff  = *pEff;
        savedBase = *pBase;
        savedPre  = *pPre;
        savedSuf  = *pSuf;

        const auto& br = game::activeEnumBridge();
        if (targetCls == br.gameClassDoubleRare) {
            *pPre = br.gameClassRare; *pSuf = br.gameClassRare; *pBase = br.gameClassMagical;
        } else if (targetCls == br.gameClassMiDoubleRare) {
            *pPre = br.gameClassRare; *pSuf = br.gameClassRare; *pBase = br.gameClassRare;
        } else {
            *pPre = 0; *pSuf = 0; *pEff = targetCls;
        }
    }

    ~ScopedItemClassOverride() {
        *pEff  = savedEff;
        *pBase = savedBase;
        *pPre  = savedPre;
        *pSuf  = savedSuf;
    }
};

int32_t minimapStyleToClassification(vm::MinimapStyle style) {
    switch (style) {
        case vm::MinimapStyle::EPIC:           return game::gdsfQualityToGameClass(game::gdsf_quality::kEpic);
        case vm::MinimapStyle::LEGENDARY:      return game::gdsfQualityToGameClass(game::gdsf_quality::kLegendary);
        case vm::MinimapStyle::DOUBLE_RARE:    return game::gdsfQualityToGameClass(game::gdsf_quality::kDoubleRare);
        case vm::MinimapStyle::MI_DOUBLE_RARE: return game::gdsfQualityToGameClass(game::gdsf_quality::kMiDoubleRare);
        default: return -1;
    }
}

void hkUpdate(void* engine, int dtMs) {
    auto& rt = SuperFilterRuntime::instance();
    rt.initLootFilterBgTexture();
    rt.tickMainThread();
    o_update(engine, dtMs);
}

bool hkPassLootFilter(const void* item, int ignoreMode) {
    // ignoreMode != 0（例如按住 Alt 显示全部）沿用原版逻辑
    if (ignoreMode != 0 || !item) {
        return o_passLootFilter(item, ignoreMode);
    }
    // 遵循原版 0x18032731d 保护：破损/不可拾取内部物体永不显示（经桥接层屏蔽游戏版本号）
    const auto& a = game::api();
    if (a.getItemClassification && a.getItemClassification(item, true) == game::activeEnumBridge().gameClassBroken) {
        return false;
    }
    vm::FilterDecision dec;
    if (SuperFilterRuntime::instance().evaluateItem(item, dec)) {
        if (dec.visibility == vm::VisibilityAction::SHOW) return true;
        if (dec.visibility == vm::VisibilityAction::HIDE) return false;
    }
    return o_passLootFilter(item, ignoreMode);
}

void hkCreateBeamLoop(void* item) {
    if (!item || t_inHookOverride) {
        o_createBeamLoop(item);
        return;
    }
    vm::FilterDecision dec;
    auto& rt = SuperFilterRuntime::instance();
    if (!rt.evaluateItem(item, dec)) {
        o_createBeamLoop(item);
        return;
    }

    const auto& a = game::api();
    const uint32_t oid = a.getObjectId ? a.getObjectId(item) : 0;

    // 强制隐藏或关闭光柱：不生成任何常驻光柱
    if (dec.visibility == vm::VisibilityAction::HIDE || dec.beam == vm::BeamStyle::NONE) {
        rt.beamManager().destroyBeamOnItem(item);
        *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(item) + game::kOffItemBeamRequested) = 0;
        rt.beamManager().noteAppliedStyle(oid, vm::BeamStyle::NONE);
        return;
    }

    if (dec.beam != vm::BeamStyle::KEEP) {
        const int32_t targetCls = game::BeamManager::classificationForStyle(dec.beam);
        if (targetCls >= 0) {
            rt.beamManager().destroyBeamOnItem(item);
            t_inHookOverride = true;
            {
                ScopedItemClassOverride guard(item, targetCls);
                o_createBeamLoop(item);
            }
            t_inHookOverride = false;
            rt.beamManager().noteAppliedStyle(oid, dec.beam);
            return;
        }
    }

    o_createBeamLoop(item);
}

void hkCreateBeamEnd(void* item) {
    if (!item || t_inHookOverride) {
        o_createBeamEnd(item);
        return;
    }
    vm::FilterDecision dec;
    auto& rt = SuperFilterRuntime::instance();
    if (!rt.evaluateItem(item, dec)) {
        o_createBeamEnd(item);
        return;
    }
    if (dec.visibility == vm::VisibilityAction::HIDE || dec.beam == vm::BeamStyle::NONE) {
        return;
    }
    if (dec.beam != vm::BeamStyle::KEEP) {
        const int32_t targetCls = game::BeamManager::classificationForStyle(dec.beam);
        if (targetCls >= 0) {
            t_inHookOverride = true;
            {
                ScopedItemClassOverride guard(item, targetCls);
                o_createBeamEnd(item);
            }
            t_inHookOverride = false;
            return;
        }
    }
    o_createBeamEnd(item);
}

void hkToggleLootBeam(void* item, bool show) {
    if (!item || t_inHookOverride) {
        o_toggleLootBeam(item, show);
        return;
    }
    vm::FilterDecision dec;
    auto& rt = SuperFilterRuntime::instance();
    if (!rt.evaluateItem(item, dec)) {
        o_toggleLootBeam(item, show);
        return;
    }

    const auto& a = game::api();
    const uint32_t oid = a.getObjectId ? a.getObjectId(item) : 0;

    if (dec.visibility == vm::VisibilityAction::HIDE || dec.beam == vm::BeamStyle::NONE) {
        rt.beamManager().destroyBeamOnItem(item);
        rt.beamManager().noteAppliedStyle(oid, vm::BeamStyle::NONE);
        return;
    }

    auto* beamSlot = reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(item) + game::kOffItemBeamLoop);
    if (dec.beam != vm::BeamStyle::KEEP) {
        vm::BeamStyle prev{};
        const bool sameApplied = rt.beamManager().getAppliedStyle(oid, prev) && (prev == dec.beam) && (*beamSlot != nullptr);
        if (!sameApplied) {
            const int32_t targetCls = game::BeamManager::classificationForStyle(dec.beam);
            if (targetCls >= 0) {
                rt.beamManager().destroyBeamOnItem(item);
                t_inHookOverride = true;
                {
                    ScopedItemClassOverride guard(item, targetCls);
                    o_createBeamLoop(item);
                }
                t_inHookOverride = false;
                rt.beamManager().noteAppliedStyle(oid, dec.beam);
            }
        }
        o_toggleLootBeam(item, show);
        return;
    }

    // 规则切回 KEEP 时，若此前挂过自定义光柱，则恢复原版光柱
    vm::BeamStyle prev{};
    if (rt.beamManager().getAppliedStyle(oid, prev)) {
        rt.beamManager().destroyBeamOnItem(item);
        rt.beamManager().forgetItem(oid);
        t_inHookOverride = true;
        o_createBeamLoop(item);
        t_inHookOverride = false;
    }
    o_toggleLootBeam(item, show);
}

void hkAppendDetailMapData(void* item, void* outMinimapVec) {
    if (!item || t_inHookOverride) {
        o_appendDetailMap(item, outMinimapVec);
        return;
    }
    vm::FilterDecision dec;
    auto& rt = SuperFilterRuntime::instance();
    if (!rt.evaluateItem(item, dec)) {
        o_appendDetailMap(item, outMinimapVec);
        return;
    }

    if (dec.visibility == vm::VisibilityAction::HIDE || dec.minimap == vm::MinimapStyle::NONE) {
        return;
    }
    if (dec.minimap == vm::MinimapStyle::KEEP) {
        o_appendDetailMap(item, outMinimapVec);
        return;
    }

    const int32_t targetCls = minimapStyleToClassification(dec.minimap);
    if (targetCls < 0) {
        o_appendDetailMap(item, outMinimapVec);
        return;
    }

    t_inHookOverride = true;
    {
        ScopedItemClassOverride guard(item, targetCls);
        o_appendDetailMap(item, outMinimapVec);
    }
    t_inHookOverride = false;
}

void hkPlayDropSound(void* item) {
    if (!item || t_inHookOverride) {
        o_playDropSound(item);
        return;
    }
    vm::FilterDecision dec;
    if (SuperFilterRuntime::instance().evaluateItem(item, dec)) {
        if (dec.visibility == vm::VisibilityAction::HIDE || dec.sound == vm::SoundStyle::NONE) {
            return;
        }
    }
    o_playDropSound(item);
}

void hkOnPickup(void* item, void* character) {
    const auto& a = game::api();
    if (item && a.getObjectId) {
        SuperFilterRuntime::instance().onItemPickedUp(a.getObjectId(item));
    }
    o_onPickup(item, character);
}

void hkRenderRect(void* canvas, const game::GameRect* dst, const game::GameRect* src,
                  const void* renderTex, const game::GameColor* color) {
    if (dst && renderTex) {
        auto& rt = SuperFilterRuntime::instance();
        if (renderTex == rt.lootFilterBgRenderTex()) {
            rt.noteLootFilterPanelRendered(*dst);
        }
    }
    o_renderRect(canvas, dst, src, renderTex, color);
}

void hkRenderStyledRect(void* canvas, const game::GameRect* dst, const game::GameRect* src,
                        const void* renderTex, const void* name, const game::GameColor* color, float f) {
    if (dst && renderTex) {
        auto& rt = SuperFilterRuntime::instance();
        if (renderTex == rt.lootFilterBgRenderTex()) {
            rt.noteLootFilterPanelRendered(*dst);
        }
    }
    o_renderStyledRect(canvas, dst, src, renderTex, name, color, f);
}

bool createHook(void* target, void* detour, void** orig, const char* name) {
    if (!target) return true;
    const MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st != MH_OK) {
        logf("[hooks] MH_CreateHook(%s) 失败: %d", name, static_cast<int>(st));
        return false;
    }
    return true;
}

}  // namespace

bool install() {
    const auto& a = game::api();
    bool ok = true;
    ok &= createHook(reinterpret_cast<void*>(a.update), reinterpret_cast<void*>(&hkUpdate), reinterpret_cast<void**>(&o_update), "GameEngine::Update");
    ok &= createHook(reinterpret_cast<void*>(a.passLootFilter), reinterpret_cast<void*>(&hkPassLootFilter), reinterpret_cast<void**>(&o_passLootFilter), "Item::PassLootFilter");
    ok &= createHook(reinterpret_cast<void*>(a.createBeamLoop), reinterpret_cast<void*>(&hkCreateBeamLoop), reinterpret_cast<void**>(&o_createBeamLoop), "Item::CreateBeamLoop");
    ok &= createHook(reinterpret_cast<void*>(a.createBeamEnd), reinterpret_cast<void*>(&hkCreateBeamEnd), reinterpret_cast<void**>(&o_createBeamEnd), "Item::CreateBeamEnd");
    ok &= createHook(reinterpret_cast<void*>(a.toggleLootBeam), reinterpret_cast<void*>(&hkToggleLootBeam), reinterpret_cast<void**>(&o_toggleLootBeam), "Item::ToggleLootBeam");
    ok &= createHook(reinterpret_cast<void*>(a.appendDetailMapData), reinterpret_cast<void*>(&hkAppendDetailMapData), reinterpret_cast<void**>(&o_appendDetailMap), "Item::AppendDetailMapData");
    ok &= createHook(reinterpret_cast<void*>(a.playDropSound), reinterpret_cast<void*>(&hkPlayDropSound), reinterpret_cast<void**>(&o_playDropSound), "Item::PlayDropSound");
    ok &= createHook(reinterpret_cast<void*>(a.onPickup), reinterpret_cast<void*>(&hkOnPickup), reinterpret_cast<void**>(&o_onPickup), "Item::OnPickup");
    ok &= createHook(reinterpret_cast<void*>(a.renderRect), reinterpret_cast<void*>(&hkRenderRect), reinterpret_cast<void**>(&o_renderRect), "GraphicsCanvas::RenderRect");
    ok &= createHook(reinterpret_cast<void*>(a.renderStyledRect), reinterpret_cast<void*>(&hkRenderStyledRect), reinterpret_cast<void**>(&o_renderStyledRect), "GraphicsCanvas::RenderStyledRect");

    if (!ok) return false;
    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        logf("[hooks] MH_EnableHook 失败");
        return false;
    }
    logf("[hooks] 游戏逻辑、光柱、小地图、音效与面板追踪钩子安装完成 (10 hooks)");
    return true;
}

void uninstall() {
    MH_DisableHook(MH_ALL_HOOKS);
}

}  // namespace hooks
}  // namespace gdsf
