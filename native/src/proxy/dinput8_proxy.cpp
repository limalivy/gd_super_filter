// dinput8.dll 代理（x64）：游戏 DirectInput.dll 启动时加载，再把 GDSuperFilter.dll 载入本进程。
// - 完整转发 System32\dinput8.dll 的全部 6 个导出；
// - 与 GDIB 使用的 x64\winmm.dll 完全正交，可同进程零冲突共存；
// - 自动跳过 crashreporter.exe 并防止重复载入。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

// 身份标记（静态存储，避免额外增加非 dinput8 导出）
static const char kGdsfProxySignature[] __attribute__((used)) = "GDSF_DINPUT8_PROXY_V1";

namespace {

using GenericFn = UINT_PTR(WINAPI*)(UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR, UINT_PTR);

LONG    g_loaderState = 0;
HMODULE g_real = nullptr;
LONG    g_realState = 0;

std::wstring proxyLogPath() {
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    if (n > 0 && n < MAX_PATH * 2) {
        std::wstring base(buf, n);
        base += L"\\GDSuperFilter";
        CreateDirectoryW(base.c_str(), nullptr);
        std::wstring logs = base + L"\\logs";
        CreateDirectoryW(logs.c_str(), nullptr);
        return logs + L"\\proxy.log";
    }
    n = GetTempPathW(MAX_PATH, buf);
    if (n > 0 && n < MAX_PATH) {
        return std::wstring(buf, n) + L"gdsf_proxy.log";
    }
    return L"gdsf_proxy.log";
}

void logLine(const char* text) {
    const std::wstring path = proxyLogPath();
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, nullptr, FILE_END);
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char prefix[32];
    const int pn = std::snprintf(prefix, sizeof(prefix), "[%02u:%02u:%02u.%03u] ",
                                 st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    DWORD written = 0;
    if (pn > 0) WriteFile(h, prefix, static_cast<DWORD>(pn), &written, nullptr);
    WriteFile(h, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    WriteFile(h, "\r\n", 2, &written, nullptr);
    CloseHandle(h);
}

HMODULE realDinput8() {
    if (g_real) return g_real;
    if (InterlockedCompareExchange(&g_realState, 1, 0) == 0) {
        wchar_t dir[MAX_PATH] = {};
        const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::wstring path(dir, n);
            path += L"\\dinput8.dll";
            g_real = LoadLibraryW(path.c_str());
        }
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[gdsf-dinput8] real System32\\dinput8.dll = %p",
                      static_cast<void*>(g_real));
        logLine(buf);
        InterlockedExchange(&g_realState, 2);
        return g_real;
    }
    for (int i = 0; i < 3000; ++i) {
        if (InterlockedCompareExchange(&g_realState, 2, 2) != 1) break;
        Sleep(1);
    }
    return g_real;
}

GenericFn realProc(const char* name) {
    HMODULE m = realDinput8();
    return m ? reinterpret_cast<GenericFn>(GetProcAddress(m, name)) : nullptr;
}

bool fileExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring mainDllPath(HMODULE self) {
    wchar_t buf[MAX_PATH * 2] = {};
    // 1) 开发用环境变量
    DWORD n = GetEnvironmentVariableW(L"GDSF_DLL", buf, MAX_PATH * 2);
    if (n > 0 && n < MAX_PATH * 2 && fileExists(buf)) return buf;

    // 2) 标准安装路径：%LOCALAPPDATA%\GDSuperFilter\GDSuperFilter.dll
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    if (n > 0 && n < MAX_PATH * 2) {
        std::wstring p(buf, n);
        p += L"\\GDSuperFilter\\GDSuperFilter.dll";
        if (fileExists(p)) return p;
    }

    // 3) 同目录兜底
    n = GetModuleFileNameW(self, buf, MAX_PATH * 2);
    if (n > 0 && n < MAX_PATH * 2) {
        std::wstring p(buf, n);
        const size_t slash = p.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            p.resize(slash + 1);
            p += L"GDSuperFilter.dll";
            if (fileExists(p)) return p;
        }
    }
    return {};
}

DWORD WINAPI loaderThread(LPVOID param) {
    HMODULE self = static_cast<HMODULE>(param);
    char buf[256];
    std::snprintf(buf, sizeof(buf), "[gdsf-dinput8:%s] attached pid=%lu",
                  kGdsfProxySignature, GetCurrentProcessId());
    logLine(buf);

    // 跳过崩溃上报进程
    wchar_t exe[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0) {
        const std::wstring path(exe);
        const size_t slash = path.find_last_of(L"\\/");
        const std::wstring base = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
        if (lstrcmpiW(base.c_str(), L"crashreporter.exe") == 0) {
            logLine("[gdsf-dinput8] host is crashreporter.exe, skip");
            return 0;
        }
    }

    if (GetModuleHandleW(L"GDSuperFilter.dll") != nullptr) {
        logLine("[gdsf-dinput8] GDSuperFilter.dll 已在进程中加载，跳过重复载入");
        return 0;
    }

    const std::wstring dllPath = mainDllPath(self);
    if (dllPath.empty()) {
        logLine("[gdsf-dinput8] 未找到 GDSuperFilter.dll，仅作为透明 dinput8.dll 代理运行");
        return 0;
    }
    HMODULE mod = LoadLibraryW(dllPath.c_str());
    std::snprintf(buf, sizeof(buf), "[gdsf-dinput8] LoadLibrary(GDSuperFilter.dll) = %p (err=%lu)",
                  static_cast<void*>(mod), mod ? 0UL : GetLastError());
    logLine(buf);
    if (mod) {
        using AttachFn = int(__cdecl*)(void);
        auto attach = reinterpret_cast<AttachFn>(reinterpret_cast<void*>(GetProcAddress(mod, "gdsf_attach_game")));
        if (attach) attach();
    }
    return 0;
}

}  // namespace

#define FORWARD_DINPUT8(name)                                                                           \
    extern "C" __declspec(dllexport) UINT_PTR WINAPI name(UINT_PTR a1, UINT_PTR a2, UINT_PTR a3,        \
                                                          UINT_PTR a4, UINT_PTR a5, UINT_PTR a6) {      \
        static GenericFn cached = nullptr;                                                              \
        if (!cached) cached = realProc(#name);                                                          \
        return cached ? cached(a1, a2, a3, a4, a5, a6) : 0;                                             \
    }

FORWARD_DINPUT8(DirectInput8Create)
FORWARD_DINPUT8(DllCanUnloadNow)
FORWARD_DINPUT8(DllGetClassObject)
FORWARD_DINPUT8(DllRegisterServer)
FORWARD_DINPUT8(DllUnregisterServer)
FORWARD_DINPUT8(GetdfDIJoystick)

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        if (InterlockedCompareExchange(&g_loaderState, 1, 0) == 0) {
            HANDLE th = CreateThread(nullptr, 0, loaderThread, hinst, 0, nullptr);
            if (th) CloseHandle(th);
        }
    }
    return TRUE;
}
