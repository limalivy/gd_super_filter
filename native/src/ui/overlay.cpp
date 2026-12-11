#include "ui/overlay.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "MinHook.h"
#include "app/logger.h"
#include "app/runtime.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace gdsf {
namespace overlay {
namespace {

constexpr UINT kIdxPresent  = 8;
constexpr UINT kIdxResize   = 13;
constexpr UINT kIdxPresent1 = 22;

using PresentFn  = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(WINAPI*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeFn   = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

PresentFn  o_present  = nullptr;
Present1Fn o_present1 = nullptr;
ResizeFn   o_resize   = nullptr;

ID3D11Device*           g_device   = nullptr;
ID3D11DeviceContext*    g_context  = nullptr;
ID3D11RenderTargetView* g_rtv      = nullptr;
ID3D11Texture2D*        g_bb       = nullptr;
HWND                    g_hwnd     = nullptr;
WNDPROC                 g_origProc = nullptr;

bool g_initTried = false;
bool g_ready     = false;
bool g_disabled  = false;

struct HitRect {
    float x = 0, y = 0, w = 0, h = 0;
    bool  active = false;
};
HitRect g_widgetRect{};
HitRect g_hudRect{};
std::atomic<bool> g_comboOpen{false};
std::atomic<bool> g_hudOpen{false};

bool pointInRect(const HitRect& r, int px, int py, float extraH) {
    if (!r.active) return false;
    return px >= r.x - 4 && px <= r.x + r.w + 4 &&
           py >= r.y - 4 && py <= r.y + r.h + extraH;
}

bool pointInAnyOverlay(int px, int py) {
    const float extra = g_comboOpen.load(std::memory_order_acquire) ? 220.0f : 4.0f;
    return pointInRect(g_widgetRect, px, py, extra) || pointInRect(g_hudRect, px, py, extra);
}

const char* visLabel(vm::VisibilityAction v) {
    switch (v) {
        case vm::VisibilityAction::SHOW: return "显示";
        case vm::VisibilityAction::HIDE: return "隐藏";
        default: return "原版";
    }
}

const char* beamLabel(vm::BeamStyle b) {
    switch (b) {
        case vm::BeamStyle::NONE: return "无";
        case vm::BeamStyle::EPIC: return "蓝柱";
        case vm::BeamStyle::LEGENDARY: return "紫柱";
        case vm::BeamStyle::DOUBLE_RARE: return "双绿";
        case vm::BeamStyle::MI_DOUBLE_RARE: return "特绿双绿";
        case vm::BeamStyle::ASCENDANT_DOUBLE_RARE: return "升华双绿";
        default: return "-";
    }
}

LRESULT CALLBACK hkWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_F9 && ((lp & (1LL << 30)) == 0)) {
        const bool next = !g_hudOpen.load(std::memory_order_acquire);
        g_hudOpen.store(next, std::memory_order_release);
        logf("[overlay] F9 切换实时监控面板 -> %s", next ? "打开" : "关闭");
        return 0;
    }
    if (g_ready && !g_disabled && (g_widgetRect.active || g_hudRect.active)) {
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp);
        const bool isMouse = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST);
        if (isMouse) {
            const int mx = static_cast<short>(LOWORD(lp));
            const int my = static_cast<short>(HIWORD(lp));
            if (pointInAnyOverlay(mx, my) && ImGui::GetIO().WantCaptureMouse) {
                return 0;
            }
        }
    }
    return CallWindowProcW(g_origProc, hwnd, msg, wp, lp);
}

void disableOverlay(const char* why, HRESULT hr) {
    if (g_disabled) return;
    logf("[overlay] 设备异常 0x%08lX → 永久停用渲染（%s）", static_cast<unsigned long>(hr), why);
    g_disabled = true;
    g_ready = false;
    g_widgetRect.active = false;
    g_hudRect.active = false;
}

void releaseRTV() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
    if (g_bb)  { g_bb->Release();  g_bb  = nullptr; }
}

bool ensureRTV(IDXGISwapChain* sc) {
    ID3D11Texture2D* curBb = nullptr;
    if (FAILED(sc->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void**>(&curBb))) || !curBb) {
        return false;
    }
    if (curBb == g_bb && g_rtv) {
        curBb->Release();
        return true;
    }
    releaseRTV();
    const HRESULT hr = g_device->CreateRenderTargetView(curBb, nullptr, &g_rtv);
    if (FAILED(hr)) {
        curBb->Release();
        return false;
    }
    g_bb = curBb;
    return true;
}

void loadFont(ImGuiIO& io) {
    char winDir[MAX_PATH] = {};
    const UINT n = GetWindowsDirectoryA(winDir, MAX_PATH);
    std::string msyh = (n > 0 && n < MAX_PATH)
        ? (std::string(winDir, n) + "\\Fonts\\msyh.ttc")
        : std::string("C:\\Windows\\Fonts\\msyh.ttc");
    ImFontConfig cfg;
    cfg.OversampleH = 1;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = true;
    if (GetFileAttributesA(msyh.c_str()) != INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontFromFileTTF(msyh.c_str(), 18.0f, &cfg, io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    } else {
        io.Fonts->AddFontDefault();
    }
}

void initGraphics(IDXGISwapChain* sc) {
    g_initTried = true;
    if (FAILED(sc->GetDevice(IID_ID3D11Device, reinterpret_cast<void**>(&g_device))) || !g_device) {
        logf("[overlay] GetDevice 失败");
        return;
    }
    g_device->GetImmediateContext(&g_context);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    loadFont(io);

    // Grim Dawn 暗金奇幻风配色
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 4.0f;
    st.FrameRounding = 3.0f;
    st.WindowBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.Colors[ImGuiCol_WindowBg]      = ImVec4(0.08f, 0.08f, 0.09f, 0.92f);
    st.Colors[ImGuiCol_TitleBg]       = ImVec4(0.12f, 0.10f, 0.08f, 0.96f);
    st.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.22f, 0.17f, 0.09f, 0.98f);
    st.Colors[ImGuiCol_Border]        = ImVec4(0.60f, 0.48f, 0.25f, 0.85f);
    st.Colors[ImGuiCol_FrameBg]       = ImVec4(0.16f, 0.14f, 0.12f, 0.95f);
    st.Colors[ImGuiCol_FrameBgHovered]= ImVec4(0.26f, 0.22f, 0.16f, 0.95f);
    st.Colors[ImGuiCol_Button]        = ImVec4(0.24f, 0.20f, 0.13f, 0.95f);
    st.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.36f, 0.29f, 0.17f, 0.98f);
    st.Colors[ImGuiCol_CheckMark]     = ImVec4(0.95f, 0.78f, 0.32f, 1.00f);
    st.Colors[ImGuiCol_Text]          = ImVec4(0.93f, 0.90f, 0.82f, 1.00f);
    st.Colors[ImGuiCol_PopupBg]       = ImVec4(0.10f, 0.09f, 0.08f, 0.96f);

    ImGui_ImplDX11_Init(g_device, g_context);

    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    g_hwnd = desc.OutputWindow;
    if (g_hwnd) {
        ImGui_ImplWin32_Init(g_hwnd);
        g_origProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(hkWndProc)));
    }
    if (!ensureRTV(sc)) {
        logf("[overlay] CreateRenderTargetView 失败");
        return;
    }
    g_ready = true;
    logf("[overlay] OVERLAY ready (hwnd=%p)", static_cast<void*>(g_hwnd));
}

void drawEmbeddedFilterControls(IDXGISwapChain* sc) {
    if (g_disabled) return;
    if (!g_initTried) initGraphics(sc);
    if (!g_ready || !g_device || !g_context) return;

    const HRESULT removed = g_device->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        disableOverlay("GetDeviceRemovedReason", removed);
        return;
    }

    auto& rt = SuperFilterRuntime::instance();
    game::GameRect panelRect{};
    float uiScale = 1.0f;
    const bool panelVisible = rt.isLootFilterPanelVisibleNow(panelRect, uiScale);
    const bool hudVisible = g_hudOpen.load(std::memory_order_acquire);
    rt.advancePresentFrame();

    if (!panelVisible && !hudVisible) {
        g_widgetRect.active = false;
        g_hudRect.active = false;
        g_comboOpen.store(false, std::memory_order_release);
        return;
    }

    if (!ensureRTV(sc)) return;

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    const UiSnapshot snap = rt.uiSnapshot();
    bool anyComboOpen = false;

    // 1) 原版战利品过滤器窗口内嵌控制条
    if (panelVisible) {
        const float barW = 350.0f * uiScale;
        const float barH = 74.0f * uiScale;
        const float barX = panelRect.x + panelRect.w * 0.605f;
        const float barY = panelRect.y + panelRect.h * 0.835f;
        g_widgetRect = {barX, barY, barW, barH, true};

        ImGui::SetNextWindowPos(ImVec2(barX, barY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(barW, barH), ImGuiCond_Always);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                       ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

        if (ImGui::Begin("##gdsf_embedded_bar", nullptr, flags)) {
            bool en = snap.enabled;
            if (ImGui::Checkbox("超级过滤", &en)) {
                rt.setEnabledFromUi(en);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("按 F9 可随时打开实时诊断面板\n状态：%s\n已连扩展：%zu 个",
                                  snap.statusText.c_str(), snap.providers.size());
            }

            ImGui::SameLine();
            ImGui::SetNextItemWidth(barW - 125.0f * uiScale);
            const char* preview = snap.activeProfile.empty() ? "(无方案)" : snap.activeProfile.c_str();
            if (ImGui::BeginCombo("##gdsf_profile", preview)) {
                anyComboOpen = true;
                for (const auto& p : snap.profiles) {
                    const bool sel = (p == snap.activeProfile);
                    if (ImGui::Selectable(p.c_str(), sel)) {
                        rt.selectProfileFromUi(p);
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::TextColored(en ? ImVec4(0.45f, 0.90f, 0.45f, 1.0f) : ImVec4(0.70f, 0.68f, 0.62f, 1.0f),
                               "%s | F9诊断", snap.statusText.c_str());
        }
        ImGui::End();
    } else {
        g_widgetRect.active = false;
    }

    // 2) F9 实时测试与诊断监控面板
    if (hudVisible) {
        ImGui::SetNextWindowPos(ImVec2(24.0f, 24.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(500.0f, 360.0f), ImGuiCond_FirstUseEver);
        bool open = true;
        if (ImGui::Begin("GDSuperFilter 实时监控面板 (F9 隐藏)", &open, ImGuiWindowFlags_NoSavedSettings)) {
            const ImVec2 pos = ImGui::GetWindowPos();
            const ImVec2 sz  = ImGui::GetWindowSize();
            g_hudRect = {pos.x, pos.y, sz.x, sz.y, true};

            bool en = snap.enabled;
            if (ImGui::Checkbox("启用超级过滤", &en)) {
                rt.setEnabledFromUi(en);
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(190.0f);
            const char* preview = snap.activeProfile.empty() ? "(无方案)" : snap.activeProfile.c_str();
            if (ImGui::BeginCombo("方案##hud", preview)) {
                anyComboOpen = true;
                for (const auto& p : snap.profiles) {
                    const bool sel = (p == snap.activeProfile);
                    if (ImGui::Selectable(p.c_str(), sel)) {
                        rt.selectProfileFromUi(p);
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("刷新缓存")) {
                rt.forceInvalidateCache();
            }

            ImGui::TextColored(ImVec4(0.88f, 0.76f, 0.40f, 1.0f),
                               "状态: %s | 扩展: %zu", snap.statusText.c_str(), snap.providers.size());
            if (!snap.providers.empty()) {
                std::string joined;
                for (size_t i = 0; i < snap.providers.size(); ++i) {
                    if (i > 0) joined += " | ";
                    joined += snap.providers[i];
                }
                ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f), "已连实现: %s", joined.c_str());
            }
            ImGui::Text("评估总计: %llu  |  显示: %llu  |  隐藏: %llu  |  回退原版: %llu",
                        static_cast<unsigned long long>(snap.evalTotal),
                        static_cast<unsigned long long>(snap.evalShow),
                        static_cast<unsigned long long>(snap.evalHide),
                        static_cast<unsigned long long>(snap.evalVanilla));
            ImGui::Separator();

            if (ImGui::BeginTable("eval_tbl", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
                ImGui::TableSetupColumn("底材 DBR", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("品质", ImGuiTableColumnFlags_WidthFixed, 42.0f);
                ImGui::TableSetupColumn("决策", ImGuiTableColumnFlags_WidthFixed, 46.0f);
                ImGui::TableSetupColumn("光柱", ImGuiTableColumnFlags_WidthFixed, 68.0f);
                ImGui::TableSetupColumn("规则", ImGuiTableColumnFlags_WidthFixed, 48.0f);
                ImGui::TableHeadersRow();

                for (const auto& e : snap.recentEvals) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(e.baseName.c_str());
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%d", e.classification);
                    ImGui::TableSetColumnIndex(2);
                    const ImVec4 c = (e.visibility == vm::VisibilityAction::SHOW)
                                         ? ImVec4(0.45f, 0.92f, 0.45f, 1.0f)
                                         : (e.visibility == vm::VisibilityAction::HIDE
                                                ? ImVec4(0.95f, 0.45f, 0.45f, 1.0f)
                                                : ImVec4(0.75f, 0.75f, 0.75f, 1.0f));
                    ImGui::TextColored(c, "%s", visLabel(e.visibility));
                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextUnformatted(beamLabel(e.beam));
                    ImGui::TableSetColumnIndex(4);
                    if (e.matched) ImGui::Text("#%u", e.matchedRule);
                    else ImGui::TextUnformatted("-");
                }
                ImGui::EndTable();
            }
        }
        ImGui::End();
        if (!open) g_hudOpen.store(false, std::memory_order_release);
    } else {
        g_hudRect.active = false;
    }

    g_comboOpen.store(anyComboOpen, std::memory_order_release);

    ImGui::Render();
    DXGI_SWAP_CHAIN_DESC bd{};
    if (SUCCEEDED(sc->GetDesc(&bd)) && bd.BufferDesc.Width > 0 && bd.BufferDesc.Height > 0) {
        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(bd.BufferDesc.Width);
        vp.Height = static_cast<float>(bd.BufferDesc.Height);
        vp.MaxDepth = 1.0f;
        g_context->RSSetViewports(1, &vp);
    }
    g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

HRESULT WINAPI hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    drawEmbeddedFilterControls(sc);
    const HRESULT hr = o_present(sc, sync, flags);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        disableOverlay("Present", hr);
    }
    return hr;
}

HRESULT WINAPI hkPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    drawEmbeddedFilterControls(sc);
    const HRESULT hr = o_present1(sc, sync, flags, params);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        disableOverlay("Present1", hr);
    }
    return hr;
}

HRESULT WINAPI hkResizeBuffers(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    releaseRTV();
    if (g_ready) ImGui_ImplDX11_InvalidateDeviceObjects();
    const HRESULT hr = o_resize(sc, count, w, h, fmt, flags);
    if (g_ready) ImGui_ImplDX11_CreateDeviceObjects();
    return hr;
}

bool addrInDxgi(const void* p) {
    HMODULE dxgi = GetModuleHandleA("dxgi.dll");
    if (!p || !dxgi) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    return mbi.AllocationBase == static_cast<void*>(dxgi);
}

bool patchVtableSlot(void** vtbl, UINT index, void* hook, const char* name, void** outOriginal) {
    if (!vtbl || !outOriginal) return false;
    void* original = vtbl[index];
    if (!original || original == hook) return false;
    DWORD oldProtect = 0;
    if (!VirtualProtect(&vtbl[index], sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        logf("[overlay] VirtualProtect(%s) 失败 err=%lu", name, GetLastError());
        return false;
    }
    *outOriginal = original;
    vtbl[index] = hook;
    DWORD ignored = 0;
    VirtualProtect(&vtbl[index], sizeof(void*), oldProtect, &ignored);
    logf("[overlay] 已通过 vtable 链式挂钩 [%u] %s (原=%p)", index, name, original);
    return true;
}

bool findSwapChainVtable(void**& outVtbl, void**& outVtbl1) {
    outVtbl = nullptr;
    outVtbl1 = nullptr;

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"GDSFDummyDXGIWindow";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return false;

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
        &sd, &sc, &dev, &fl, &ctx);

    bool ok = false;
    if (SUCCEEDED(hr) && sc) {
        outVtbl = *reinterpret_cast<void***>(sc);
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&sc1))) && sc1) {
            outVtbl1 = *reinterpret_cast<void***>(sc1);
            sc1->Release();
        }
        ok = (outVtbl != nullptr && outVtbl[kIdxPresent] != nullptr && outVtbl[kIdxResize] != nullptr);
    }

    if (sc) sc->Release();
    if (ctx) ctx->Release();
    if (dev) dev->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

}  // namespace

bool install() {
    // 等待游戏的 d3d11.dll 就绪，避免过早拉起显卡驱动初始化
    const ULONGLONG waitStart = GetTickCount64();
    while (!GetModuleHandleA("d3d11.dll") && (GetTickCount64() - waitStart) < 15000) {
        Sleep(20);
    }

    void** vt = nullptr;
    void** vt1 = nullptr;
    if (!findSwapChainVtable(vt, vt1)) {
        logf("[overlay] 获取 DXGI 交换链虚表失败，跳过面板内嵌 UI");
        return false;
    }

    void* pPresent = vt[kIdxPresent];
    void* pResize = vt[kIdxResize];
    void* pPresent1 = (vt1 != nullptr) ? vt1[kIdxPresent1] : nullptr;

    // 关键共存策略：
    // 1) 若槽位仍在 dxgi.dll 内（单独运行或先于 GDIB 安装），用 MinHook inline 挂钩，
    //    保持 vtable 指针仍指向 dxgi.dll，确保后续 GDIB 的 slotInDxgi() 预检 100% 通过；
    // 2) 若槽位已被 GDIB 等工具做了 vtable patch（不在 dxgi.dll 内），绝不对 GDIB.dll 函数头打 MinHook，
    //    而是改用安全 vtable 链式挂钩接在外层，确保双 Overlay 和平共存。
    if (addrInDxgi(pPresent) && addrInDxgi(pResize)) {
        if (MH_CreateHook(pPresent, reinterpret_cast<void*>(&hkPresent), reinterpret_cast<void**>(&o_present)) != MH_OK ||
            MH_CreateHook(pResize, reinterpret_cast<void*>(&hkResizeBuffers), reinterpret_cast<void**>(&o_resize)) != MH_OK) {
            logf("[overlay] 安装 Present/ResizeBuffers inline 钩子失败");
            return false;
        }
        if (pPresent1 && addrInDxgi(pPresent1)) {
            MH_CreateHook(pPresent1, reinterpret_cast<void*>(&hkPresent1), reinterpret_cast<void**>(&o_present1));
        }
        MH_EnableHook(MH_ALL_HOOKS);
        logf("[overlay] DXGI Present inline 钩子安装完成 (present1=%p)", pPresent1);
        return true;
    }

    logf("[overlay] 检测到 SwapChain vtable 已被前置工具挂钩 (Present=%p Resize=%p)，启用安全 vtable 链式共存模式",
         pPresent, pResize);
    if (!patchVtableSlot(vt, kIdxPresent, reinterpret_cast<void*>(&hkPresent), "Present", reinterpret_cast<void**>(&o_present)) ||
        !patchVtableSlot(vt, kIdxResize, reinterpret_cast<void*>(&hkResizeBuffers), "ResizeBuffers", reinterpret_cast<void**>(&o_resize))) {
        logf("[overlay] vtable 链式挂钩 Present/ResizeBuffers 失败");
        return false;
    }
    if (vt1 && vt1 == vt && pPresent1) {
        patchVtableSlot(vt1, kIdxPresent1, reinterpret_cast<void*>(&hkPresent1), "Present1", reinterpret_cast<void**>(&o_present1));
    }
    logf("[overlay] DXGI Present vtable 链式钩子安装完成");
    return true;
}

void uninstall() {
    releaseRTV();
    if (g_hwnd && g_origProc) {
        const LONG_PTR cur = GetWindowLongPtrW(g_hwnd, GWLP_WNDPROC);
        if (cur == reinterpret_cast<LONG_PTR>(hkWndProc)) {
            SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origProc));
        }
        g_origProc = nullptr;
    }
}

}  // namespace overlay
}  // namespace gdsf
