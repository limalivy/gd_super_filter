// 示例自描述外部 Provider DLL（用于端到端自动化验证统一自描述 ABI v3）
// 无需编写任何 .provider.json，直接由本 DLL 导出 gdsf_export_provider 自描述标量函数与集合函数。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstring>

#include "gdsf_ext_abi.h"

namespace {

struct SampleItem {
    const char* baseRecord;
    double oa;
    double da;
};

constexpr SampleItem kSampleStash[] = {
    {"records/items/gearaccessories/rings/d111_ring.dbr", 100.0, 60.0},
    {"records/items/gearaccessories/rings/d111_ring.dbr", 120.0, 60.0},
};

uint64_t sampleGetStateVersion(void*) { return 1; }

int32_t sampleCountCurrent(const GdsfItemViewV1* item, const GdsfExtValue*, uint32_t,
                           GdsfExtValue* out, void*) {
    if (!item || !out) return GDSF_EXT_ERROR;
    int32_t cnt = 0;
    for (const auto& s : kSampleStash) {
        if (item->baseRecord && std::strcmp(item->baseRecord, s.baseRecord) == 0) ++cnt;
    }
    out->type = GDSF_VAL_INT32;
    out->i32 = cnt;
    return GDSF_EXT_OK;
}

int32_t sampleElemReadStat(uint8_t statKind, uint32_t a, uint32_t b, uint32_t, double* outVal, void* ud) {
    const auto* si = static_cast<const SampleItem*>(ud);
    if (!si || !outVal) return GDSF_EXT_ERROR;
    if (statKind == GDSF_ELEM_STAT_CHAR && a == 21 && b == 0) { *outVal = si->oa; return GDSF_EXT_OK; }
    if (statKind == GDSF_ELEM_STAT_CHAR && a == 23 && b == 0) { *outVal = si->da; return GDSF_EXT_OK; }
    *outVal = 0.0;
    return GDSF_EXT_OK;
}

int32_t sampleIterateSameBase(const GdsfItemViewV1* cur, const GdsfExtValue*, uint32_t,
                              GdsfElemVisitorFn visitor, void* vmCtx, void*) {
    if (!cur || !visitor) return GDSF_EXT_ERROR;
    for (const auto& s : kSampleStash) {
        if (cur->baseRecord && cur->baseRecord[0] && std::strcmp(cur->baseRecord, s.baseRecord) != 0) continue;
        GdsfItemViewV1 view{};
        view.structSize = sizeof(GdsfItemViewV1);
        view.baseRecord = s.baseRecord;
        GdsfExtElemV1 elem{};
        elem.structSize = sizeof(GdsfExtElemV1);
        elem.view = &view;
        elem.readStat = &sampleElemReadStat;
        elem.elemUserData = const_cast<SampleItem*>(&s);
        if (visitor(&elem, vmCtx) != 0) break;
    }
    return GDSF_EXT_OK;
}

const GdsfExtArgOptionDesc kScopeOptions[] = {
    {"当前模式 (SC/HC)", "0"},
    {"全部模式合计",     "1"},
};

const GdsfExtArgDesc kScopeArg[] = {
    {"scope", "统计范围", GDSF_VAL_INT32, "0", 2, kScopeOptions},
};

const GdsfExtFnDesc kSampleFunctions[] = {
    {
        "count_current_item",
        "仓库中该装备数量",
        "查询当前掉落装备在外部仓库中已收藏的数量（自描述 DLL 导出示例）",
        "外部仓库",
        285,
        GDSF_VAL_INT32,
        1,
        kScopeArg,
        &sampleCountCurrent,
        nullptr,
    },
};

const GdsfExtCollectionDesc kSampleCollections[] = {
    {
        "same_base",
        "仓库同底材装备集合",
        "遍历外部仓库中与当前掉落同底材的装备，供 all_of / any_of / max_of / count_of 等聚合公式使用",
        "外部仓库",
        285,
        1,
        kScopeArg,
        &sampleIterateSameBase,
        nullptr,
    },
};

const GdsfProviderDesc kSampleProvider = {
    sizeof(GdsfProviderDesc),
    GDSF_EXT_ABI_VERSION,
    "sample_stash",
    "示例自描述外部仓库 (DLL)",
    "1.0.0",
    "无需 .provider.json 的自描述外部 Provider DLL 示例（含标量与集合接口）",
    &sampleGetStateVersion,
    1,
    kSampleFunctions,
    1,
    kSampleCollections,
    nullptr,
};

}  // namespace

extern "C" __declspec(dllexport) const GdsfProviderDesc* gdsf_export_provider(void) {
    return &kSampleProvider;
}
