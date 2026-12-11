// GDSuperFilter.dll 入口 + 统一自描述 Provider / Schema / 校验与模拟纯 C 导出
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>

#include "MinHook.h"
#include "app/logger.h"
#include "app/runtime.h"
#include "game/hooks.h"
#include "game/symbols.h"
#include "gdsf_ext_abi.h"
#include "ui/overlay.h"
#include "vm/gdsf_ast.h"
#include "vm/gdsf_compiler.h"
#include "vm/gdsf_syntax.h"
#include "vm/gdsf_typechecker.h"
#include "vm/mini_json.h"
#include "vm/runtime_schema.h"
#include "vm/sfbin_format.h"
#include "vm/sim_bridge.h"

namespace {

std::atomic<bool> g_gameAttachRequested{false};
std::atomic<bool> g_gameAttached{false};

// ---- 高精度耗时计时器与无状态 C ABI 性能调试日志 (%LOCALAPPDATA%\GDSuperFilter\logs\dll_perf.log) ----

double qpcNowMs() {
    static const double invFreqMs = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return (f.QuadPart > 0) ? (1000.0 / static_cast<double>(f.QuadPart)) : 0.0;
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * invFreqMs;
}

void perfLogf(const char* fmt, ...) {
    static std::mutex mu;
    static HANDLE hFile = INVALID_HANDLE_VALUE;
    static bool initialized = false;

    std::lock_guard<std::mutex> lk(mu);
    if (!initialized) {
        initialized = true;
        wchar_t localApp[MAX_PATH * 2] = {};
        const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH * 2);
        std::wstring dir = (n > 0 && n < MAX_PATH * 2) ? (std::wstring(localApp, n) + L"\\GDSuperFilter") : L".\\GDSuperFilter";
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring logDir = dir + L"\\logs";
        CreateDirectoryW(logDir.c_str(), nullptr);
        std::wstring logPath = logDir + L"\\dll_perf.log";
        hFile = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (hFile == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char line[1024];
    int head = std::snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u][pid=%lu] ",
                             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
    if (head < 0) return;

    va_list ap;
    va_start(ap, fmt);
    int body = std::vsnprintf(line + head, sizeof(line) - static_cast<size_t>(head) - 2, fmt, ap);
    va_end(ap);
    if (body < 0) body = 0;

    size_t len = static_cast<size_t>(head) + static_cast<size_t>(body);
    if (len >= sizeof(line) - 2) len = sizeof(line) - 3;
    line[len++] = '\r';
    line[len++] = '\n';
    DWORD written = 0;
    WriteFile(hFile, line, static_cast<DWORD>(len), &written, nullptr);
}

int32_t writeStringToOutBuf(const std::string& src, char* outBuf, uint32_t bufSize, uint32_t* outLen) {
    const uint32_t needed = static_cast<uint32_t>(src.size());
    if (outLen) *outLen = needed;
    if (!outBuf || bufSize == 0) {
        return 1;  // 仅查询长度
    }
    if (bufSize <= needed) {
        return -2;  // 缓冲不足（需含结尾 '\0'）
    }
    if (needed > 0) std::memcpy(outBuf, src.data(), needed);
    outBuf[needed] = '\0';
    return 0;
}

bool isHostGrimDawnProcess() {
    wchar_t exe[MAX_PATH * 2] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) return false;
    const std::wstring path(exe, n);
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring base = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
    return lstrcmpiW(base.c_str(), L"Grim Dawn.exe") == 0;
}

// 确保进程启动满 15 秒后再安装 D3D11/DXGI 钩子，避免在启动首帧与 Steam Overlay 争抢 SwapChain
void waitForProcessStability() {
    FILETIME create{}, ex{}, k{}, u{};
    ULARGE_INTEGER created{};
    if (GetProcessTimes(GetCurrentProcess(), &create, &ex, &k, &u)) {
        created.LowPart = create.dwLowDateTime;
        created.HighPart = create.dwHighDateTime;
    }
    if (created.QuadPart != 0) {
        FILETIME nowFt{};
        GetSystemTimeAsFileTime(&nowFt);
        ULARGE_INTEGER now{};
        now.LowPart = nowFt.dwLowDateTime;
        now.HighPart = nowFt.dwHighDateTime;
        const ULONGLONG upMs = (now.QuadPart > created.QuadPart)
                                   ? ((now.QuadPart - created.QuadPart) / 10000ULL)
                                   : 0ULL;
        if (upMs < 15000ULL) {
            const DWORD waitMs = static_cast<DWORD>(15000ULL - upMs);
            gdsf::logf("[init] 早期注入：进程已启动 %llu ms，等待 %lu ms 避开 Steam Overlay 初始化窗口",
                       static_cast<unsigned long long>(upMs), waitMs);
            Sleep(waitMs);
        }
    } else {
        gdsf::logf("[init] 无法获取进程启动时间，安全等待 15000 ms");
        Sleep(15000);
    }
}

// 进程内跨工具初始化互斥锁（与 GDIB 共享同一锁名）：
// 彻底串行化 MinHook 的 Freeze() 全线程挂起与 DXGI 交换链安装窗口，防止双工具在 15s 同毫秒唤醒互锁死锁。
struct ScopedHookInitMutex {
    HANDLE handle = nullptr;
    bool locked = false;

    ScopedHookInitMutex() {
        wchar_t name[96] = {};
        std::swprintf(name, sizeof(name) / sizeof(name[0]), L"Local\\GD_Tool_HookInit_%lu", GetCurrentProcessId());
        handle = CreateMutexW(nullptr, FALSE, name);
        if (handle) {
            const DWORD rc = WaitForSingleObject(handle, 15000);
            locked = (rc == WAIT_OBJECT_0 || rc == WAIT_ABANDONED);
        }
    }
    ~ScopedHookInitMutex() {
        if (handle) {
            if (locked) ReleaseMutex(handle);
            CloseHandle(handle);
        }
    }
};

DWORD WINAPI initThread(LPVOID) {
    gdsf::logf("=== GDSuperFilter 载入 pid=%lu ===", GetCurrentProcessId());
    waitForProcessStability();

    if (!gdsf::game::preflight()) {
        gdsf::logf("[init] 预检未通过，安全停用 GDSuperFilter");
        return 0;
    }
    if (!gdsf::game::resolveSymbols()) {
        gdsf::logf("[init] 必需符号解析失败，安全停用 GDSuperFilter");
        return 0;
    }

    // 确保主引擎单例就绪
    const auto& api = gdsf::game::api();
    for (int i = 0; i < 100; ++i) {
        if (api.gGameEngine && *api.gGameEngine && api.gEngine && *api.gEngine) break;
        Sleep(200);
    }

    gdsf::SuperFilterRuntime::instance().initDirectories();

    {
        ScopedHookInitMutex hookGuard;
        if (MH_Initialize() != MH_OK) {
            gdsf::logf("[init] MH_Initialize 失败");
            return 0;
        }
        if (!gdsf::hooks::install()) {
            gdsf::logf("[init] 游戏钩子安装失败");
            return 0;
        }
        gdsf::overlay::install();
    }
    g_gameAttached.store(true, std::memory_order_release);
    gdsf::logf("=== GDSuperFilter 初始化全部完成（游戏内按 F9 可呼出/隐藏实时监控面板）===");
    return 0;
}

}  // namespace

// ---- 1. 游戏进程显式接入入口（由代理 DLL 调用；桌面端加载本 DLL 时绝不触发）----

extern "C" __declspec(dllexport) int32_t gdsf_attach_game(void) {
    bool expected = false;
    if (!g_gameAttachRequested.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return 0;  // 幂等
    }
    HANDLE th = CreateThread(nullptr, 0, initThread, nullptr, 0, nullptr);
    if (!th) {
        g_gameAttachRequested.store(false, std::memory_order_release);
        return -1;
    }
    CloseHandle(th);
    return 0;
}

extern "C" __declspec(dllexport) int32_t gdsf_is_game_attached(void) {
    return g_gameAttachRequested.load(std::memory_order_acquire) ? 1 : 0;
}

// ---- 2. 权威运行时 Schema 导出（单一事实来源：游戏指纹 + 属性 + 枚举 + 动作 + VM 能力）----

extern "C" __declspec(dllexport) const char* gdsf_get_schema_json(uint32_t* outLen) {
    const std::string& json = gdsf::vm::getRuntimeSchemaJson();
    if (outLen) *outLen = static_cast<uint32_t>(json.size());
    return json.c_str();
}

// ---- 3. 统一自描述外部 Provider Push 注册 / 注销 / 查询 / 离线 DLL 自省 ----

extern "C" __declspec(dllexport) int32_t gdsf_register_provider(const GdsfProviderDesc* provider) {
    const int32_t rc = gdsf::SuperFilterRuntime::instance().extRegistry().registerProvider(provider);
    if (rc == 0 && provider && provider->providerId) {
        gdsf::logf("[ext] Push 注册外部自描述 Provider 成功: %s (%s, %u 标量 / %u 集合)",
                   provider->providerId,
                   (provider->displayName && provider->displayName[0]) ? provider->displayName : provider->providerId,
                   provider->functionCount, provider->collectionCount);
    } else if (rc == 1 && provider && provider->providerId) {
        gdsf::logf("[ext] Push 注册冲突跳过: %s (%s)，该契约已由其他实现占用",
                   provider->providerId,
                   (provider->displayName && provider->displayName[0]) ? provider->displayName : provider->providerId);
    }
    return rc;
}

extern "C" __declspec(dllexport) void gdsf_unregister_provider(const char* providerId) {
    gdsf::SuperFilterRuntime::instance().extRegistry().unregisterProvider(providerId);
    if (providerId) {
        gdsf::logf("[ext] 已注销外部 Provider: %s", providerId);
    }
}

extern "C" __declspec(dllexport) int32_t gdsf_get_providers_json(
    char* outBuf, uint32_t bufSize, uint32_t* outLen) {
    const std::string json = gdsf::SuperFilterRuntime::instance().extRegistry().serializeAllProvidersJson();
    return writeStringToOutBuf(json, outBuf, bufSize, outLen);
}

extern "C" __declspec(dllexport) int32_t gdsf_inspect_provider_dll_json(
    const wchar_t* dllPath, char* outBuf, uint32_t bufSize, uint32_t* outLen) {
    if (!dllPath || dllPath[0] == L'\0') return -1;
    HMODULE existing = GetModuleHandleW(dllPath);
    HMODULE mod = existing ? existing : LoadLibraryW(dllPath);
    if (!mod) return -3;

    auto exportFn = reinterpret_cast<GdsfExportProviderFn>(
        reinterpret_cast<void*>(GetProcAddress(mod, "gdsf_export_provider")));
    if (!exportFn) {
        if (!existing) FreeLibrary(mod);
        return -4;
    }

    const GdsfProviderDesc* desc = exportFn();
    if (!desc || desc->structSize < sizeof(GdsfProviderDesc) ||
        desc->abiVersion != GDSF_EXT_ABI_VERSION ||
        !desc->providerId || desc->providerId[0] == '\0') {
        if (!existing) FreeLibrary(mod);
        return -5;
    }

    const std::string json = gdsf::vm::serializeProviderDescToJson(*desc);
    if (!existing) FreeLibrary(mod);
    return writeStringToOutBuf(json, outBuf, bufSize, outLen);
}

// ---- 4. 无状态 .sfbin 校验器与真实 C++ VM 模拟器导出（供桌面端零漂移复用）----

extern "C" __declspec(dllexport) int32_t gdsf_verify_sfbin(
    const uint8_t* data, uint32_t size, char* errBuf, uint32_t errBufSize) {
    std::string err;
    if (gdsf::vm::verifySfbinBytes(data, size, err)) {
        if (errBuf && errBufSize > 0) errBuf[0] = '\0';
        return 0;
    }
    if (errBuf && errBufSize > 0) {
        const size_t n = (err.size() < errBufSize - 1) ? err.size() : (errBufSize - 1);
        std::memcpy(errBuf, err.data(), n);
        errBuf[n] = '\0';
    }
    return -1;
}

extern "C" __declspec(dllexport) int32_t gdsf_simulate_sfbin(
    const uint8_t* sfbin,
    uint32_t       sfbinSize,
    const char*    simItemJson,
    char*          outResultJson,
    uint32_t       outBufSize,
    uint32_t*      outLen) {
    const double t0 = qpcNowMs();
    const std::string res = gdsf::vm::simulateSfbinJson(sfbin, sfbinSize, simItemJson);
    const double t1 = qpcNowMs();
    const bool isQuery = (!outResultJson || outBufSize == 0);
    perfLogf("[dll-perf] gdsf_simulate_sfbin phase=%s sfbinB=%u itemJsonB=%zu outB=%zu total=%.3fms",
             isQuery ? "query" : "write", sfbinSize,
             simItemJson ? std::strlen(simItemJson) : 0u, res.size(), t1 - t0);
    return writeStringToOutBuf(res, outResultJson, outBufSize, outLen);
}

// ---- 5. 无状态 .gdsf 解析、格式化、静态类型检查、.sfbin 编译器与游戏目录诊断导出 ----

namespace {

int32_t writeBytesToOutBuf(const std::vector<uint8_t>& src, uint8_t* outBuf, uint32_t bufSize, uint32_t* outLen) {
    const uint32_t needed = static_cast<uint32_t>(src.size());
    if (outLen) *outLen = needed;
    if (!outBuf || bufSize == 0) return 1;
    if (bufSize < needed) return -2;
    if (needed > 0) std::memcpy(outBuf, src.data(), needed);
    return 0;
}

bool readFileSizeAndPeTimestamp(const std::wstring& path, uint64_t& outSize, uint32_t& outTs) {
    outSize = 0;
    outTs = 0;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 64) {
        CloseHandle(h);
        return false;
    }
    outSize = static_cast<uint64_t>(sz.QuadPart);
    uint8_t dos[64] = {};
    DWORD rd = 0;
    if (ReadFile(h, dos, 64, &rd, nullptr) && rd == 64) {
        int32_t peOff = 0;
        std::memcpy(&peOff, dos + 0x3C, 4);
        if (peOff >= 0 && static_cast<int64_t>(peOff) + 12 <= sz.QuadPart) {
            LARGE_INTEGER pos{};
            pos.QuadPart = peOff + 8;
            if (SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) {
                uint32_t ts = 0;
                if (ReadFile(h, &ts, 4, &rd, nullptr) && rd == 4) {
                    outTs = ts;
                }
            }
        }
    }
    CloseHandle(h);
    return true;
}

bool fileContainsAsciiMarkerW(const std::wstring& path, const char* marker) {
    if (!marker || marker[0] == '\0') return false;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::string buf(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD rd = 0;
    const BOOL ok = ReadFile(h, &buf[0], static_cast<DWORD>(buf.size()), &rd, nullptr);
    CloseHandle(h);
    return ok && rd == buf.size() && buf.find(marker) != std::string::npos;
}

bool fileExistsW(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool dirExistsW(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::string wideToUtf8Local(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWideLocal(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], n);
    return out;
}

// 仅服务桌面端/离线无状态 C ABI 的轻量词典映射缓存：
// - 游戏进程 (Grim Dawn.exe) 热路径完全不访问此缓存（0 字节内存占用、0 锁竞争、0 副作用）；
// - 传入 "@cached" 时 O(1) 复用已通过 gdsf_set_catalog_map_json 同步的词典；
// - 传入完整 JSON 时按 (size, fnv1a64) 命中单槽缓存，避免重复解析 4MB 词典；
// - 传入 nullptr 或 "" 时严格返回空指针（保留显式无词典语义，不污染单元测试）。
struct AbiCatalogCache {
    std::mutex mu;
    std::shared_ptr<const gdsf::vm::CatalogExpandMap> pinnedMap;
    size_t pinnedLen = 0;
    uint64_t pinnedHash = 0;

    std::shared_ptr<const gdsf::vm::CatalogExpandMap> adhocMap;
    size_t adhocLen = 0;
    uint64_t adhocHash = 0;
};

AbiCatalogCache& abiCatalogCache() {
    static AbiCatalogCache c;
    return c;
}

std::shared_ptr<const gdsf::vm::CatalogExpandMap> resolveAbiCatalogMap(const char* catalogMapJson) {
    if (!catalogMapJson || catalogMapJson[0] == '\0') return nullptr;
    auto& c = abiCatalogCache();
    if (std::strcmp(catalogMapJson, "@cached") == 0) {
        std::lock_guard<std::mutex> lk(c.mu);
        return c.pinnedMap;
    }

    const size_t len = std::strlen(catalogMapJson);
    const uint64_t h = gdsf::vm::fnv1a64(std::string_view(catalogMapJson, len));
    {
        std::lock_guard<std::mutex> lk(c.mu);
        if (c.pinnedMap && c.pinnedLen == len && c.pinnedHash == h) return c.pinnedMap;
        if (c.adhocMap && c.adhocLen == len && c.adhocHash == h) return c.adhocMap;
    }

    auto parsed = std::make_shared<gdsf::vm::CatalogExpandMap>(gdsf::vm::parseCatalogExpandMapJson(catalogMapJson));
    if (parsed->empty()) return nullptr;
    {
        std::lock_guard<std::mutex> lk(c.mu);
        c.adhocMap = parsed;
        c.adhocLen = len;
        c.adhocHash = h;
    }
    return parsed;
}

}  // namespace

extern "C" __declspec(dllexport) int32_t gdsf_set_catalog_map_json(const char* catalogMapJson) {
    const double t0 = qpcNowMs();
    auto& c = abiCatalogCache();
    if (!catalogMapJson || catalogMapJson[0] == '\0') {
        std::lock_guard<std::mutex> lk(c.mu);
        c.pinnedMap.reset();
        c.pinnedLen = 0;
        c.pinnedHash = 0;
        return 0;
    }
    const size_t len = std::strlen(catalogMapJson);
    const uint64_t h = gdsf::vm::fnv1a64(std::string_view(catalogMapJson, len));
    {
        std::lock_guard<std::mutex> lk(c.mu);
        if (c.pinnedMap && c.pinnedLen == len && c.pinnedHash == h) {
            perfLogf("[dll-perf] gdsf_set_catalog_map_json hit=1 catB=%zu total=%.3fms", len, qpcNowMs() - t0);
            return 0;
        }
    }
    auto parsed = std::make_shared<gdsf::vm::CatalogExpandMap>(gdsf::vm::parseCatalogExpandMapJson(catalogMapJson));
    {
        std::lock_guard<std::mutex> lk(c.mu);
        c.pinnedMap = parsed->empty() ? nullptr : std::move(parsed);
        c.pinnedLen = len;
        c.pinnedHash = h;
    }
    perfLogf("[dll-perf] gdsf_set_catalog_map_json hit=0 catB=%zu total=%.3fms", len, qpcNowMs() - t0);
    return 0;
}

extern "C" __declspec(dllexport) int32_t gdsf_parse_profile_json(
    const char* gdsfUtf8,
    const char* catalogMapJson,
    const char* defaultId,
    char*       outJson,
    uint32_t    bufSize,
    uint32_t*   outLen) {
    const double t0 = qpcNowMs();
    const std::string src = gdsfUtf8 ? gdsfUtf8 : "";
    const std::string defId = (defaultId && defaultId[0]) ? defaultId : "default";
    const auto catMap = resolveAbiCatalogMap(catalogMapJson);
    const double tCat = qpcNowMs();
    const auto parsed = gdsf::vm::parseProfileGdsf(src, catMap.get(), defId);
    const double tParse = qpcNowMs();

    std::string json;
    json.reserve(512);
    json += "{\"success\":";
    json += (parsed.success ? "true" : "false");
    if (parsed.success) {
        json += ",\"value\":";
        gdsf::vm::serializeProfileToJson(parsed.value, json);
    }
    json += ",\"errors\":[";
    for (size_t i = 0; i < parsed.errors.size(); ++i) {
        if (i > 0) json.push_back(',');
        gdsf::vm::appendJsonString(json, parsed.errors[i]);
    }
    json += "]}";
    const double tEnd = qpcNowMs();
    perfLogf("[dll-perf] gdsf_parse_profile_json phase=%s srcB=%zu catB=%zu outB=%zu catMap=%.3fms parse=%.3fms ser=%.3fms total=%.3fms ok=%d",
             (!outJson || bufSize == 0) ? "query" : "write",
             src.size(), catalogMapJson ? std::strlen(catalogMapJson) : 0u, json.size(),
             tCat - t0, tParse - tCat, tEnd - tParse, tEnd - t0, parsed.success ? 1 : 0);
    return writeStringToOutBuf(json, outJson, bufSize, outLen);
}

extern "C" __declspec(dllexport) int32_t gdsf_parse_rules_json(
    const char* gdsfUtf8,
    const char* catalogMapJson,
    char*       outJson,
    uint32_t    bufSize,
    uint32_t*   outLen) {
    const double t0 = qpcNowMs();
    const std::string src = gdsfUtf8 ? gdsfUtf8 : "";
    const auto catMap = resolveAbiCatalogMap(catalogMapJson);
    const double tCat = qpcNowMs();
    const auto parsed = gdsf::vm::parseRulesGdsf(src, catMap.get());
    const double tParse = qpcNowMs();

    std::string json;
    json.reserve(512);
    json += "{\"success\":";
    json += (parsed.success ? "true" : "false");
    if (parsed.success) {
        json += ",\"value\":[";
        for (size_t i = 0; i < parsed.value.size(); ++i) {
            if (i > 0) json.push_back(',');
            gdsf::vm::serializeRuleToJson(parsed.value[i], json);
        }
        json.push_back(']');
    }
    json += ",\"errors\":[";
    for (size_t i = 0; i < parsed.errors.size(); ++i) {
        if (i > 0) json.push_back(',');
        gdsf::vm::appendJsonString(json, parsed.errors[i]);
    }
    json += "]}";
    const double tEnd = qpcNowMs();
    perfLogf("[dll-perf] gdsf_parse_rules_json phase=%s srcB=%zu catB=%zu outB=%zu catMap=%.3fms parse=%.3fms ser=%.3fms total=%.3fms",
             (!outJson || bufSize == 0) ? "query" : "write",
             src.size(), catalogMapJson ? std::strlen(catalogMapJson) : 0u, json.size(),
             tCat - t0, tParse - tCat, tEnd - tParse, tEnd - t0);
    return writeStringToOutBuf(json, outJson, bufSize, outLen);
}

extern "C" __declspec(dllexport) int32_t gdsf_format_profile_gdsf(
    const char* profileAstJson,
    const char* catalogMapJson,
    char*       outGdsf,
    uint32_t    bufSize,
    uint32_t*   outLen) {
    if (!profileAstJson || profileAstJson[0] == '\0') return -1;
    const double t0 = qpcNowMs();
    gdsf::vm::JVal root;
    if (!gdsf::vm::parseMiniJson(profileAstJson, root)) return -3;
    gdsf::vm::FilterProfileAst profile;
    if (!gdsf::vm::parseProfileFromJson(root, profile)) return -4;
    const double tAst = qpcNowMs();
    const auto catMap = resolveAbiCatalogMap(catalogMapJson);
    const double tCat = qpcNowMs();
    const std::string text = gdsf::vm::formatProfileGdsf(profile, catMap.get());
    const double tEnd = qpcNowMs();
    perfLogf("[dll-perf] gdsf_format_profile_gdsf phase=%s astB=%zu catB=%zu outB=%zu ast=%.3fms catMap=%.3fms fmt=%.3fms total=%.3fms",
             (!outGdsf || bufSize == 0) ? "query" : "write",
             std::strlen(profileAstJson), catalogMapJson ? std::strlen(catalogMapJson) : 0u, text.size(),
             tAst - t0, tCat - tAst, tEnd - tCat, tEnd - t0);
    return writeStringToOutBuf(text, outGdsf, bufSize, outLen);
}

extern "C" __declspec(dllexport) int32_t gdsf_format_rule_gdsf(
    const char* ruleAstJson,
    const char* catalogMapJson,
    char*       outGdsf,
    uint32_t    bufSize,
    uint32_t*   outLen) {
    if (!ruleAstJson || ruleAstJson[0] == '\0') return -1;
    const double t0 = qpcNowMs();
    gdsf::vm::JVal root;
    if (!gdsf::vm::parseMiniJson(ruleAstJson, root)) return -3;
    gdsf::vm::FilterRuleAst rule;
    if (!gdsf::vm::parseRuleFromJson(root, rule)) return -4;
    const double tAst = qpcNowMs();
    const auto catMap = resolveAbiCatalogMap(catalogMapJson);
    const double tCat = qpcNowMs();
    const std::string text = gdsf::vm::formatRuleGdsf(rule, catMap.get());
    const double tEnd = qpcNowMs();
    perfLogf("[dll-perf] gdsf_format_rule_gdsf phase=%s astB=%zu catB=%zu outB=%zu ast=%.3fms catMap=%.3fms fmt=%.3fms total=%.3fms",
             (!outGdsf || bufSize == 0) ? "query" : "write",
             std::strlen(ruleAstJson), catalogMapJson ? std::strlen(catalogMapJson) : 0u, text.size(),
             tAst - t0, tCat - tAst, tEnd - tCat, tEnd - t0);
    return writeStringToOutBuf(text, outGdsf, bufSize, outLen);
}

extern "C" __declspec(dllexport) int32_t gdsf_check_rule_json(
    const char* ruleAstJson,
    const char* providersJson,
    char*       outJson,
    uint32_t    bufSize,
    uint32_t*   outLen) {
    const double t0 = qpcNowMs();
    std::vector<std::string> errors;
    if (!ruleAstJson || ruleAstJson[0] == '\0') {
        errors.push_back("规则 AST JSON 为空");
    } else {
        gdsf::vm::JVal root;
        gdsf::vm::FilterRuleAst rule;
        if (!gdsf::vm::parseMiniJson(ruleAstJson, root) || !gdsf::vm::parseRuleFromJson(root, rule)) {
            errors.push_back("无法解析规则 AST JSON");
        } else {
            gdsf::vm::ProviderMap provs;
            const gdsf::vm::ProviderMap* provPtr = nullptr;
            if (providersJson && providersJson[0] != '\0') {
                gdsf::vm::mergeProvidersFromJson(providersJson, provs);
                provPtr = &provs;
            }
            gdsf::vm::checkRuleTypes(rule, provPtr, [&](const std::string& msg) { errors.push_back(msg); });
        }
    }
    std::string json = "{\"ok\":";
    json += (errors.empty() ? "true" : "false");
    json += ",\"errors\":[";
    for (size_t i = 0; i < errors.size(); ++i) {
        if (i > 0) json.push_back(',');
        gdsf::vm::appendJsonString(json, errors[i]);
    }
    json += "]}";
    const double tEnd = qpcNowMs();
    perfLogf("[dll-perf] gdsf_check_rule_json phase=%s astB=%zu provB=%zu errs=%zu total=%.3fms",
             (!outJson || bufSize == 0) ? "query" : "write",
             ruleAstJson ? std::strlen(ruleAstJson) : 0u,
             providersJson ? std::strlen(providersJson) : 0u,
             errors.size(), tEnd - t0);
    return writeStringToOutBuf(json, outJson, bufSize, outLen);
}

extern "C" __declspec(dllexport) int32_t gdsf_compile_profile_json(
    const char* profileAstJson,
    const char* catalogMapJson,
    const char* providersJson,
    uint8_t*    outSfbin,
    uint32_t    sfbinBufSize,
    uint32_t*   outSfbinLen,
    char*       outDiagJson,
    uint32_t    diagBufSize,
    uint32_t*   outDiagLen) {
    const double t0 = qpcNowMs();
    double tAst = t0, tCat = t0, tComp = t0;
    gdsf::vm::GdsfCompileOutput comp;
    if (!profileAstJson || profileAstJson[0] == '\0') {
        comp.errors.push_back(gdsf::vm::GdsfCompileDiagnostic{true, -1, "", "配置方案为空"});
    } else {
        gdsf::vm::JVal root;
        gdsf::vm::FilterProfileAst profile;
        if (!gdsf::vm::parseMiniJson(profileAstJson, root) || !gdsf::vm::parseProfileFromJson(root, profile)) {
            comp.errors.push_back(gdsf::vm::GdsfCompileDiagnostic{true, -1, "", "无法解析配置方案 AST JSON"});
        } else {
            tAst = qpcNowMs();
            const auto catMap = resolveAbiCatalogMap(catalogMapJson);
            tCat = qpcNowMs();
            gdsf::vm::ProviderMap extraProvs;
            if (providersJson && providersJson[0] != '\0') {
                gdsf::vm::mergeProvidersFromJson(providersJson, extraProvs);
            }
            comp = gdsf::vm::compileProfileAst(
                profile,
                extraProvs.empty() ? nullptr : &extraProvs,
                catMap.get());
            tComp = qpcNowMs();
        }
    }

    const std::string diag = gdsf::vm::serializeCompileOutputJson(comp);
    const double tEnd = qpcNowMs();
    perfLogf("[dll-perf] gdsf_compile_profile_json phase=%s astB=%zu catB=%zu sfbinB=%zu ast=%.3fms catMap=%.3fms compile=%.3fms total=%.3fms ok=%d",
             (!outDiagJson || diagBufSize == 0) ? "query" : "write",
             profileAstJson ? std::strlen(profileAstJson) : 0u,
             catalogMapJson ? std::strlen(catalogMapJson) : 0u,
             comp.bytecode.size(), tAst - t0, tCat - tAst, tComp - tCat, tEnd - t0, comp.success ? 1 : 0);
    const int32_t drc = writeStringToOutBuf(diag, outDiagJson, diagBufSize, outDiagLen);
    const int32_t brc = writeBytesToOutBuf(comp.bytecode, outSfbin, sfbinBufSize, outSfbinLen);
    if (drc == -2 || brc == -2) return -2;
    if (drc == 1 || brc == 1) return 1;
    return 0;
}

extern "C" __declspec(dllexport) int32_t gdsf_compile_gdsf_text(
    const char* gdsfUtf8,
    const char* catalogMapJson,
    const char* providersJson,
    uint8_t*    outSfbin,
    uint32_t    sfbinBufSize,
    uint32_t*   outSfbinLen,
    char*       outDiagJson,
    uint32_t    diagBufSize,
    uint32_t*   outDiagLen) {
    const double t0 = qpcNowMs();
    const std::string src = gdsfUtf8 ? gdsfUtf8 : "";
    const auto catMap = resolveAbiCatalogMap(catalogMapJson);
    const double tCat = qpcNowMs();
    gdsf::vm::ProviderMap extraProvs;
    if (providersJson && providersJson[0] != '\0') {
        gdsf::vm::mergeProvidersFromJson(providersJson, extraProvs);
    }
    const auto comp = gdsf::vm::compileGdsfText(
        src,
        extraProvs.empty() ? nullptr : &extraProvs,
        catMap.get(),
        "default");
    const double tEnd = qpcNowMs();
    perfLogf("[dll-perf] gdsf_compile_gdsf_text phase=%s srcB=%zu catB=%zu sfbinB=%zu catMap=%.3fms compile=%.3fms total=%.3fms ok=%d",
             (!outDiagJson || diagBufSize == 0) ? "query" : "write",
             src.size(), catalogMapJson ? std::strlen(catalogMapJson) : 0u,
             comp.bytecode.size(), tCat - t0, tEnd - tCat, tEnd - t0, comp.success ? 1 : 0);

    const std::string diag = gdsf::vm::serializeCompileOutputJson(comp);
    const int32_t drc = writeStringToOutBuf(diag, outDiagJson, diagBufSize, outDiagLen);
    const int32_t brc = writeBytesToOutBuf(comp.bytecode, outSfbin, sfbinBufSize, outSfbinLen);
    if (drc == -2 || brc == -2) return -2;
    if (drc == 1 || brc == 1) return 1;
    return 0;
}

extern "C" __declspec(dllexport) int32_t gdsf_inspect_game_dir_json(
    const wchar_t* gameDir,
    const wchar_t* dataRoot,
    char*          outJson,
    uint32_t       bufSize,
    uint32_t*      outLen) {
    std::wstring root;
    if (dataRoot && dataRoot[0] != L'\0') {
        root = dataRoot;
    } else {
        wchar_t buf[MAX_PATH * 2] = {};
        const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
        root = (n > 0 && n < MAX_PATH * 2) ? (std::wstring(buf, n) + L"\\GDSuperFilter") : L".\\GDSuperFilter";
    }
    const bool runtimeInstalled = fileExistsW(root + L"\\GDSuperFilter.dll");
    const std::string recProxy = gdsf::vm::kRecommendedProxy;
    const std::string recMarker = gdsf::vm::kRecommendedProxyMarker;

    auto emitJson = [&](bool found, const std::string& gDirUtf8, uint64_t gSz, uint32_t gTs,
                        uint64_t eSz, uint32_t eTs, bool matched, bool proxyInstalled,
                        const std::string& proxyName, bool gdibDetected, const std::string& summary) {
        std::string j = "{";
        j += "\"found\":"; j += (found ? "true" : "false");
        j += ",\"gameDir\":"; gdsf::vm::appendJsonString(j, gDirUtf8);
        j += ",\"targetGameVersion\":"; gdsf::vm::appendJsonString(j, gdsf::vm::kTargetGameVersion);
        j += ",\"gameDllSize\":" + std::to_string(gSz);
        j += ",\"gameDllTimestamp\":" + std::to_string(gTs);
        j += ",\"engineDllSize\":" + std::to_string(eSz);
        j += ",\"engineDllTimestamp\":" + std::to_string(eTs);
        j += ",\"versionMatched\":"; j += (matched ? "true" : "false");
        j += ",\"proxyInstalled\":"; j += (proxyInstalled ? "true" : "false");
        j += ",\"proxyFileName\":"; gdsf::vm::appendJsonString(j, proxyName);
        j += ",\"recommendedProxy\":"; gdsf::vm::appendJsonString(j, recProxy);
        j += ",\"recommendedProxyMarker\":"; gdsf::vm::appendJsonString(j, recMarker);
        j += ",\"runtimeDllInstalled\":"; j += (runtimeInstalled ? "true" : "false");
        j += ",\"gdibDetected\":"; j += (gdibDetected ? "true" : "false");
        j += ",\"summary\":"; gdsf::vm::appendJsonString(j, summary);
        j += "}";
        return writeStringToOutBuf(j, outJson, bufSize, outLen);
    };

    if (!gameDir || gameDir[0] == L'\0' || !dirExistsW(gameDir)) {
        return emitJson(false, "", 0, 0, 0, 0, false, false, recProxy, false, "未检测到 Grim Dawn 安装目录");
    }

    const std::wstring gDirW(gameDir);
    const std::string gDirUtf8 = wideToUtf8Local(gDirW);
    const std::wstring x64Dir = gDirW + L"\\x64";
    const std::wstring gameDll = x64Dir + L"\\Game.dll";
    const std::wstring engineDll = x64Dir + L"\\Engine.dll";

    uint64_t gSz = 0, eSz = 0;
    uint32_t gTs = 0, eTs = 0;
    if (!readFileSizeAndPeTimestamp(gameDll, gSz, gTs) || !readFileSizeAndPeTimestamp(engineDll, eSz, eTs)) {
        return emitJson(false, gDirUtf8, 0, 0, 0, 0, false, false, recProxy, false, "目录下缺少 x64/Game.dll 或 x64/Engine.dll");
    }

    bool matched = false;
    if (gdsf::vm::kTargetGameModuleCount >= 2) {
        uint64_t expGSz = 0, expESz = 0;
        uint32_t expGTs = 0, expETs = 0;
        for (size_t i = 0; i < gdsf::vm::kTargetGameModuleCount; ++i) {
            if (std::strcmp(gdsf::vm::kTargetGameModules[i].name, "Game.dll") == 0) {
                expGSz = gdsf::vm::kTargetGameModules[i].fileSize;
                expGTs = gdsf::vm::kTargetGameModules[i].peTimestamp;
            } else if (std::strcmp(gdsf::vm::kTargetGameModules[i].name, "Engine.dll") == 0) {
                expESz = gdsf::vm::kTargetGameModules[i].fileSize;
                expETs = gdsf::vm::kTargetGameModules[i].peTimestamp;
            }
        }
        matched = (gSz == expGSz && gTs == expGTs && eSz == expESz && eTs == expETs);
    }

    const std::wstring recProxyPath = x64Dir + L"\\" + utf8ToWideLocal(recProxy);
    const std::wstring winmmPath = x64Dir + L"\\winmm.dll";
    const bool proxyInstalled = fileExistsW(recProxyPath) && fileContainsAsciiMarkerW(recProxyPath, recMarker.c_str());
    const std::string proxyName = recProxy;

    bool gdibDetected = fileExistsW(winmmPath) && fileContainsAsciiMarkerW(winmmPath, "GDIB_WINMM_PROXY_V1");
    if (!gdibDetected) {
        wchar_t localApp[MAX_PATH * 2] = {};
        const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH * 2);
        if (n > 0 && n < MAX_PATH * 2) {
            gdibDetected = fileExistsW(std::wstring(localApp, n) + L"\\GDIB\\GDIB.dll");
        }
    }

    std::string summary;
    if (matched) {
        summary = std::string("已匹配 Grim Dawn v") + gdsf::vm::kTargetGameVersion +
                  " (" + gdsf::vm::kTargetGameArch + ") 官方模块指纹 [来源: 运行库 DLL]";
    } else {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "模块指纹与当前运行库适配的 v%s 不一致 (Game.dll=%llu/0x%08X, Engine.dll=%llu/0x%08X)，请更新 GDSuperFilter.dll",
                      gdsf::vm::kTargetGameVersion,
                      static_cast<unsigned long long>(gSz), gTs,
                      static_cast<unsigned long long>(eSz), eTs);
        summary = buf;
    }

    return emitJson(true, gDirUtf8, gSz, gTs, eSz, eTs, matched, proxyInstalled, proxyName, gdibDetected, summary);
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        // 仅当宿主进程为 Grim Dawn.exe 时才自动接入游戏（桌面端/测试进程 LoadLibrary 零副作用）
        if (isHostGrimDawnProcess()) {
            gdsf_attach_game();
        }
    }
    return TRUE;
}
