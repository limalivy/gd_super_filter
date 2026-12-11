#pragma once
// 运行时共享状态、配置文件热重载、Provider 探测与评估调度（线程安全）

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "game/abi.h"
#include "game/beam_manager.h"
#include "game/replica_evaluator.h"
#include "vm/eval_cache.h"
#include "vm/ext_registry.h"
#include "vm/verifier.h"

namespace gdsf {

struct PanelRenderState {
    uint64_t       lastSeenFrame = 0;
    game::GameRect rect{};
    float          uiScale = 1.0f;
};

struct RecentEvalEntry {
    uint32_t             objectId = 0;
    std::string          baseName;
    int32_t              classification = 0;
    bool                 matched = false;
    uint16_t             matchedRule = 0;
    vm::VisibilityAction visibility = vm::VisibilityAction::VANILLA;
    vm::BeamStyle        beam = vm::BeamStyle::KEEP;
    vm::MinimapStyle     minimap = vm::MinimapStyle::KEEP;
};

struct UiSnapshot {
    bool                         enabled = false;
    std::string                  activeProfile;
    std::vector<std::string>     profiles;
    uint32_t                     ruleCount = 0;
    uint64_t                     programVersion = 0;
    std::string                  statusText;
    std::vector<std::string>     providers;
    uint64_t                     evalTotal = 0;
    uint64_t                     evalShow = 0;
    uint64_t                     evalHide = 0;
    uint64_t                     evalVanilla = 0;
    std::vector<RecentEvalEntry> recentEvals;
};

class SuperFilterRuntime {
public:
    static SuperFilterRuntime& instance();

    void initDirectories();
    void tickMainThread();  // 在 GameEngine::Update 每帧调用

    // 评估指定地面物品（主线程调用，内部带 EvalCache）
    bool evaluateItem(const void* item, vm::FilterDecision& outDecision);

    // UI 线程控制接口
    bool isEnabled() const { return enabled_.load(std::memory_order_acquire); }
    void setEnabledFromUi(bool en);
    void selectProfileFromUi(const std::string& profileName);
    void forceInvalidateCache();
    UiSnapshot uiSnapshot() const;

    // 面板渲染追踪（由 GraphicsCanvas::RenderRect / RenderStyledRect Hook 更新）
    void initLootFilterBgTexture();
    const void* lootFilterBgRenderTex() const { return bgRenderTex_.load(std::memory_order_acquire); }
    void noteLootFilterPanelRendered(const game::GameRect& dstRect);
    bool isLootFilterPanelVisibleNow(game::GameRect& outRect, float& outScale) const;
    void advancePresentFrame();

    // 外部模块与缓存接口
    vm::ExtRegistry& extRegistry() { return extRegistry_; }
    game::BeamManager& beamManager() { return beamManager_; }
    void onItemPickedUp(uint32_t objectId);

private:
    SuperFilterRuntime() = default;

    void scanProfilesLocked();
    void reloadStateFileIfChanged();
    void saveStateFileLocked();
    void reloadActiveProfileIfChanged();
    void pollPullProviders();
    void persistProvidersSnapshotIfChanged();
    void recordEvaluation(uint32_t objId, const std::string& basePath, int32_t cls, const vm::FilterDecision& dec);

    std::wstring baseDir_;
    std::wstring profilesDir_;
    std::wstring providersDir_;
    std::wstring statePath_;
    std::wstring providersSnapshotPath_;
    std::wstring catalogExpandMapPath_;

    mutable std::mutex mu_;
    std::atomic<bool>     enabled_{false};
    std::string           activeProfile_;
    std::vector<std::string> profileNames_;
    uint64_t              stateFileMtime_ = 0;
    uint64_t              sfbinFileMtime_ = 0;
    uint64_t              gdsfFileMtime_  = 0;
    uint64_t              catalogMapMtime_ = 0;
    uint64_t              programVersion_ = 0;
    std::atomic<uint64_t> cacheEpoch_{1};
    std::string           statusText_ = "未加载规则";

    std::shared_ptr<const vm::CompiledProgram>  program_;
    std::shared_ptr<const vm::ResolvedExtTable> resolvedExt_;
    uint64_t                                    resolvedEpoch_ = 0;

    vm::ExtRegistry          extRegistry_;
    vm::EvalCache            evalCache_;
    game::BeamManager        beamManager_;
    game::GameReplicaEvaluator replicaEvaluator_;

    // 面板定位追踪
    std::atomic<const void*> bgRenderTex_{nullptr};
    std::atomic<uint64_t>    presentFrame_{1};
    mutable std::mutex       panelMu_;
    PanelRenderState         panelState_;

    // 实时评估统计与最近记录（供 F9 监控面板与日志排查）
    std::atomic<uint64_t> evalTotal_{0};
    std::atomic<uint64_t> evalShow_{0};
    std::atomic<uint64_t> evalHide_{0};
    std::atomic<uint64_t> evalVanilla_{0};
    std::atomic<uint64_t> loggedEvalCount_{0};
    mutable std::mutex    recentMu_;
    std::deque<RecentEvalEntry> recentEvals_;

    uint64_t lastPollMs_ = 0;
    uint64_t lastProviderPollMs_ = 0;
    uint64_t lastPlayerStateHash_ = 0;
    uint64_t lastSnapshotEpoch_ = 0;

    // 游戏内运行期性能统计（每 10s 输出摘要至 runtime.log）
    uint64_t lastPerfReportMs_ = 0;
    uint64_t perfCacheHits_ = 0;
    uint64_t perfCacheMisses_ = 0;
    uint64_t perfEvalTotalUs_ = 0;
    uint64_t perfEvalMaxUs_ = 0;
    uint64_t perfVmInstsTotal_ = 0;
    uint64_t perfStatReadsTotal_ = 0;
    uint64_t perfLastRepHits_ = 0;
    uint64_t perfLastRepMats_ = 0;
};

}  // namespace gdsf
