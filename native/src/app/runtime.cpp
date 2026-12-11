#include "app/runtime.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#include "app/logger.h"
#include "game/item_inspector.h"
#include "game/symbols.h"
#include "vm/gdsf_compiler.h"
#include "vm/vm.h"

namespace gdsf {
namespace {

thread_local bool t_inEvaluateItem = false;

double qpcNowUs() {
    static const double invFreqUs = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return (f.QuadPart > 0) ? (1000000.0 / static_cast<double>(f.QuadPart)) : 0.0;
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * invFreqUs;
}

uint64_t fileMtime64(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
           fad.ftLastWriteTime.dwLowDateTime;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], n);
    return out;
}

bool readAllBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD readBytes = 0;
    const BOOL ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &readBytes, nullptr);
    CloseHandle(h);
    return ok && readBytes == out.size();
}

bool writeTextAtomic(const std::wstring& path, const std::string& content) {
    const std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != content.size()) return false;
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

bool extractJsonString(const std::string& json, const char* key, std::string& out) {
    const std::string needle = std::string("\"") + key + "\"";
    const size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    const size_t colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return false;
    const size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return false;
    std::string val;
    for (size_t i = q1 + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            val.push_back(json[++i]);
        } else if (json[i] == '"') {
            out = std::move(val);
            return true;
        } else {
            val.push_back(json[i]);
        }
    }
    return false;
}

bool extractJsonBool(const std::string& json, const char* key, bool& out) {
    const std::string needle = std::string("\"") + key + "\"";
    const size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    const size_t colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return false;
    size_t p = colon + 1;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    if (json.compare(p, 4, "true") == 0) { out = true; return true; }
    if (json.compare(p, 5, "false") == 0) { out = false; return true; }
    return false;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

std::string shortBaseName(const std::string& path) {
    if (path.empty()) return "(unknown)";
    const size_t slash = path.find_last_of("/\\");
    std::string fn = (slash == std::string::npos) ? path : path.substr(slash + 1);
    if (fn.size() > 4 && fn.compare(fn.size() - 4, 4, ".dbr") == 0) {
        fn.resize(fn.size() - 4);
    }
    return fn;
}

}  // namespace

SuperFilterRuntime& SuperFilterRuntime::instance() {
    static SuperFilterRuntime inst;
    return inst;
}

void SuperFilterRuntime::initDirectories() {
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    if (n > 0 && n < MAX_PATH * 2) {
        baseDir_.assign(buf, n);
        baseDir_ += L"\\GDSuperFilter";
    } else {
        baseDir_ = L".\\GDSuperFilter";
    }
    profilesDir_          = baseDir_ + L"\\profiles";
    providersDir_         = baseDir_ + L"\\providers";
    statePath_            = baseDir_ + L"\\state.json";
    providersSnapshotPath_= baseDir_ + L"\\providers_snapshot.json";
    catalogExpandMapPath_ = baseDir_ + L"\\catalog_expand_map.json";

    CreateDirectoryW(baseDir_.c_str(), nullptr);
    CreateDirectoryW(profilesDir_.c_str(), nullptr);
    CreateDirectoryW(providersDir_.c_str(), nullptr);

    {
        std::lock_guard<std::mutex> lk(mu_);
        scanProfilesLocked();
    }
    reloadStateFileIfChanged();
    reloadActiveProfileIfChanged();
    pollPullProviders();
    persistProvidersSnapshotIfChanged();
    logf("[runtime] 数据目录初始化完成: %s (enabled=%d, profile=%s)",
         wideToUtf8(baseDir_).c_str(), enabled_.load() ? 1 : 0, activeProfile_.c_str());
}

void SuperFilterRuntime::scanProfilesLocked() {
    profileNames_.clear();
    std::set<std::string> names;
    auto scanExt = [&](const wchar_t* ext, size_t extLen) {
        const std::wstring pat = profilesDir_ + L"\\*" + ext;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(pat.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    std::wstring fn(fd.cFileName);
                    if (fn.size() > extLen) {
                        fn.resize(fn.size() - extLen);
                        names.insert(wideToUtf8(fn));
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    };
    scanExt(L".sfbin", 6);
    scanExt(L".gdsf", 5);

    profileNames_.assign(names.begin(), names.end());
    if (activeProfile_.empty() && !profileNames_.empty()) {
        activeProfile_ = profileNames_.front();
    }
}

void SuperFilterRuntime::reloadStateFileIfChanged() {
    const uint64_t mt = fileMtime64(statePath_);
    if (mt == 0 || mt == stateFileMtime_) return;
    std::vector<uint8_t> raw;
    if (!readAllBytes(statePath_, raw)) return;
    std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());

    bool en = enabled_.load(std::memory_order_relaxed);
    std::string prof;
    // 兼容桌面端写出的 "superFilterEnabled" 与旧版 "enabled"
    const bool hasEn = extractJsonBool(text, "superFilterEnabled", en) ||
                       extractJsonBool(text, "enabled", en);
    const bool hasProf = extractJsonString(text, "activeProfile", prof);

    std::lock_guard<std::mutex> lk(mu_);
    stateFileMtime_ = mt;
    if (hasEn) enabled_.store(en, std::memory_order_release);
    if (hasProf && !prof.empty() && prof != activeProfile_) {
        activeProfile_ = prof;
        sfbinFileMtime_ = 0;
        gdsfFileMtime_ = 0;
    }
    cacheEpoch_.fetch_add(1, std::memory_order_release);
    logf("[runtime] 热加载 state.json: superFilterEnabled=%d, activeProfile=%s",
         enabled_.load() ? 1 : 0, activeProfile_.c_str());
}

void SuperFilterRuntime::saveStateFileLocked() {
    std::ostringstream oss;
    oss << "{\n"
        << "  \"superFilterEnabled\": " << (enabled_.load(std::memory_order_relaxed) ? "true" : "false") << ",\n"
        << "  \"activeProfile\": \"" << jsonEscape(activeProfile_) << "\"\n"
        << "}\n";
    if (writeTextAtomic(statePath_, oss.str())) {
        stateFileMtime_ = fileMtime64(statePath_);
    }
}

void SuperFilterRuntime::reloadActiveProfileIfChanged() {
    std::string prof;
    {
        std::lock_guard<std::mutex> lk(mu_);
        prof = activeProfile_;
    }
    if (prof.empty()) return;

    const std::wstring sfbinPath = profilesDir_ + L"\\" + utf8ToWide(prof) + L".sfbin";
    const std::wstring gdsfPath  = profilesDir_ + L"\\" + utf8ToWide(prof) + L".gdsf";
    const uint64_t sfbinMt = fileMtime64(sfbinPath);
    const uint64_t gdsfMt  = fileMtime64(gdsfPath);
    const uint64_t catMt   = fileMtime64(catalogExpandMapPath_);

    // 若 .gdsf 比 .sfbin 更新（或不存在 .sfbin），直接在游戏内使用纯 C++17 编译器编译 .gdsf 热重载
    const bool useDirectGdsf = (gdsfMt > 0) && (sfbinMt == 0 || gdsfMt > sfbinMt);
    if (useDirectGdsf) {
        if (gdsfMt == gdsfFileMtime_ && catMt == catalogMapMtime_) return;
        const double tStart = qpcNowUs();
        std::vector<uint8_t> gdsfRaw;
        if (!readAllBytes(gdsfPath, gdsfRaw)) return;
        const std::string gdsfText(reinterpret_cast<const char*>(gdsfRaw.data()), gdsfRaw.size());

        vm::CatalogExpandMap catMap;
        std::vector<uint8_t> catRaw;
        const double tCat0 = qpcNowUs();
        if (readAllBytes(catalogExpandMapPath_, catRaw)) {
            std::string catJson(reinterpret_cast<const char*>(catRaw.data()), catRaw.size());
            catMap = vm::parseCatalogExpandMapJson(catJson.c_str());
        }
        const double tCat1 = qpcNowUs();

        vm::ProviderMap extraProvs;
        const std::string regProvsJson = extRegistry_.serializeAllProvidersJson();
        if (!regProvsJson.empty()) {
            vm::mergeProvidersFromJson(regProvsJson.c_str(), extraProvs);
        }

        const auto comp = vm::compileGdsfText(gdsfText, &extraProvs, catMap.empty() ? nullptr : &catMap, prof);
        const double tComp = qpcNowUs();
        std::lock_guard<std::mutex> lk(mu_);
        gdsfFileMtime_ = gdsfMt;
        catalogMapMtime_ = catMt;
        if (!comp.success || comp.bytecode.empty()) {
            const std::string firstErr = comp.errors.empty() ? "未知编译错误" : comp.errors.front().message;
            statusText_ = "规则编译失败: " + firstErr;
            logf("[runtime][perf] 游戏内直编 %s.gdsf 失败 (catMap=%.2fms compile=%.2fms): %s",
                 prof.c_str(), (tCat1 - tCat0) / 1000.0, (tComp - tCat1) / 1000.0, firstErr.c_str());
            return;
        }
        const uint64_t nextVer = programVersion_ + 1;
        const auto vr = vm::verifyAndLoadSfbin(comp.bytecode.data(), comp.bytecode.size(), nextVer);
        const double tEnd = qpcNowUs();
        if (!vr.ok || !vr.program) {
            statusText_ = "规则校验失败: " + vr.error;
            logf("[runtime] 游戏内直编 %s.gdsf 校验失败: %s", prof.c_str(), vr.error.c_str());
            return;
        }
        programVersion_ = nextVer;
        program_ = vr.program;
        resolvedExt_ = extRegistry_.resolveFor(*program_);
        resolvedEpoch_ = extRegistry_.registryEpoch();
        cacheEpoch_.fetch_add(1, std::memory_order_release);
        statusText_ = "已直编加载 " + std::to_string(program_->ruleCount) + " 条规则 (v" + std::to_string(programVersion_) + ")";
        logf("[runtime][perf] 已直编加载 %s.gdsf (v%llu, %u 规则, %zuB) catB=%zu read=%.2fms catMap=%.2fms compile=%.2fms verify=%.2fms total=%.2fms",
             prof.c_str(), static_cast<unsigned long long>(programVersion_),
             program_->ruleCount, comp.bytecode.size(), catRaw.size(),
             (tCat0 - tStart) / 1000.0, (tCat1 - tCat0) / 1000.0,
             (tComp - tCat1) / 1000.0, (tEnd - tComp) / 1000.0, (tEnd - tStart) / 1000.0);
        return;
    }

    if (sfbinMt == 0 || sfbinMt == sfbinFileMtime_) return;

    const double tSf0 = qpcNowUs();
    std::vector<uint8_t> raw;
    if (!readAllBytes(sfbinPath, raw)) return;

    const uint64_t nextVer = programVersion_ + 1;
    const auto vr = vm::verifyAndLoadSfbin(raw.data(), raw.size(), nextVer);
    const double tSf1 = qpcNowUs();
    std::lock_guard<std::mutex> lk(mu_);
    sfbinFileMtime_ = sfbinMt;
    if (!vr.ok || !vr.program) {
        statusText_ = "规则校验失败: " + vr.error;
        logf("[runtime] 规则 %s.sfbin 校验失败: %s", prof.c_str(), vr.error.c_str());
        return;
    }
    programVersion_ = nextVer;
    program_ = vr.program;
    resolvedExt_ = extRegistry_.resolveFor(*program_);
    resolvedEpoch_ = extRegistry_.registryEpoch();
    cacheEpoch_.fetch_add(1, std::memory_order_release);
    statusText_ = "已加载 " + std::to_string(program_->ruleCount) + " 条规则 (v" + std::to_string(programVersion_) + ")";
    logf("[runtime][perf] 已加载规则 %s.sfbin (v%llu, %u 条规则, %zuB, total=%.2fms)",
         prof.c_str(), static_cast<unsigned long long>(programVersion_),
         program_->ruleCount, raw.size(), (tSf1 - tSf0) / 1000.0);
}

void SuperFilterRuntime::pollPullProviders() {
    auto tryBindModule = [&](HMODULE hm, const char* sourceTag) {
        if (!hm) return;
        auto exportFn = reinterpret_cast<GdsfExportProviderFn>(
            reinterpret_cast<void*>(GetProcAddress(hm, "gdsf_export_provider")));
        if (!exportFn) return;
        const GdsfProviderDesc* prov = exportFn();
        if (!prov || !prov->providerId || prov->providerId[0] == '\0') return;
        if (extRegistry_.hasProvider(prov->providerId)) return;

        const int32_t rc = extRegistry_.registerProvider(prov);
        if (rc == 0) {
            logf("[ext] Pull 模式自动发现并绑定自描述 Provider: %s (%s <- %s, %u 标量 / %u 集合)",
                 prov->providerId,
                 (prov->displayName && prov->displayName[0]) ? prov->displayName : prov->providerId,
                 sourceTag,
                 prov->functionCount, prov->collectionCount);
        } else if (rc == 1) {
            logf("[ext] 忽略冲突 Provider: %s (%s <- %s)，该契约已由其他实现占用",
                 prov->providerId,
                 (prov->displayName && prov->displayName[0]) ? prov->displayName : prov->providerId,
                 sourceTag);
        }
    };

    // 1) 通用同进程已加载模块探测（零硬编码工具名）：
    //    枚举当前进程所有非系统目录、非游戏主目录、非本 DLL 的已加载模块，自动发现任何导出 gdsf_export_provider 的联动工具
    //    （如 GDIB.dll、GDStash/GDIA 或未来任意第三方仓库 DLL，与启动先后顺序无关）。
    {
        wchar_t winDirBuf[MAX_PATH] = {};
        std::wstring winDir;
        const UINT wn = GetWindowsDirectoryW(winDirBuf, MAX_PATH);
        if (wn > 0 && wn < MAX_PATH) {
            winDir.assign(winDirBuf, wn);
            std::transform(winDir.begin(), winDir.end(), winDir.begin(), ::towlower);
        }

        wchar_t exeDirBuf[MAX_PATH * 2] = {};
        std::wstring exeDir;
        const DWORD en = GetModuleFileNameW(nullptr, exeDirBuf, MAX_PATH * 2);
        if (en > 0 && en < MAX_PATH * 2) {
            exeDir.assign(exeDirBuf, en);
            const size_t slash = exeDir.find_last_of(L"\\/");
            if (slash != std::wstring::npos) exeDir.resize(slash + 1);
            std::transform(exeDir.begin(), exeDir.end(), exeDir.begin(), ::towlower);
        }

        HMODULE selfMod = nullptr;
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&SuperFilterRuntime::instance),
            &selfMod);

        HMODULE mods[512] = {};
        DWORD needed = 0;
        if (EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
            const size_t count = std::min<size_t>(needed / sizeof(HMODULE), 512);
            for (size_t i = 0; i < count; ++i) {
                HMODULE hm = mods[i];
                if (!hm || hm == selfMod) continue;
                wchar_t modPath[MAX_PATH * 2] = {};
                const DWORD mn = GetModuleFileNameW(hm, modPath, MAX_PATH * 2);
                if (mn == 0 || mn >= MAX_PATH * 2) continue;
                std::wstring lowerPath(modPath, mn);
                std::transform(lowerPath.begin(), lowerPath.end(), lowerPath.begin(), ::towlower);
                if (!winDir.empty() && lowerPath.rfind(winDir, 0) == 0) continue;
                if (!exeDir.empty() && lowerPath.rfind(exeDir, 0) == 0) continue;
                if (lowerPath.find(L"\\steam\\") != std::wstring::npos &&
                    lowerPath.find(L"steamapps\\common") == std::wstring::npos) continue;

                const size_t slash = lowerPath.find_last_of(L"\\/");
                const std::string tag = "in-process:" + wideToUtf8(
                    slash == std::wstring::npos ? lowerPath : lowerPath.substr(slash + 1));
                tryBindModule(hm, tag.c_str());
            }
        }
    }

    // 2) 扫描 %LOCALAPPDATA%\GDSuperFilter\providers\*.dll 中的自描述导出 gdsf_export_provider
    const std::wstring pat = providersDir_ + L"\\*.dll";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring fullPath = providersDir_ + L"\\" + fd.cFileName;
            HMODULE hm = GetModuleHandleW(fullPath.c_str());
            if (!hm) hm = GetModuleHandleW(fd.cFileName);
            if (!hm) hm = LoadLibraryW(fullPath.c_str());
            if (!hm) continue;
            const std::string tag = wideToUtf8(fd.cFileName);
            tryBindModule(hm, tag.c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

void SuperFilterRuntime::persistProvidersSnapshotIfChanged() {
    if (providersSnapshotPath_.empty()) return;
    const uint64_t curEpoch = extRegistry_.registryEpoch();
    if (curEpoch == lastSnapshotEpoch_) return;
    const std::string json = extRegistry_.serializeAllProvidersJson();
    if (writeTextAtomic(providersSnapshotPath_, json)) {
        lastSnapshotEpoch_ = curEpoch;
    }
}

namespace {

uint64_t computePlayerStateHash(const void* player) {
    if (!player) return 0;
    const auto& a = game::api();
    uint64_t h = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(player));
    if (a.getObjectId) {
        h ^= static_cast<uint64_t>(a.getObjectId(player)) * 0x9E3779B97F4A7C15ULL;
    }
    if (a.getPlayerCharacterClass) {
        const uint64_t cls = static_cast<uint64_t>(static_cast<uint32_t>(a.getPlayerCharacterClass(player)));
        h ^= (cls + 0x517CC1B727220A95ULL + (h << 6) + (h >> 2));
    }
    if (a.getSkillManager && a.getNumMasteryPoints) {
        const void* sm = a.getSkillManager(player);
        if (sm) {
            const uint64_t pts = static_cast<uint64_t>(a.getNumMasteryPoints(sm));
            h ^= (pts + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2));
        }
    }
    return h;
}

}  // namespace

void SuperFilterRuntime::tickMainThread() {
    const uint64_t now = GetTickCount64();
    if (now - lastPollMs_ >= 500) {
        lastPollMs_ = now;
        {
            std::lock_guard<std::mutex> lk(mu_);
            scanProfilesLocked();
        }
        reloadStateFileIfChanged();
        reloadActiveProfileIfChanged();
    }
    if (now - lastProviderPollMs_ >= 2000) {
        lastProviderPollMs_ = now;
        pollPullProviders();
    }
    persistProvidersSnapshotIfChanged();

    std::shared_ptr<const vm::CompiledProgram> prog;
    uint64_t progVer = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        prog = program_;
        progVer = programVersion_;
        if (prog && extRegistry_.registryEpoch() != resolvedEpoch_) {
            resolvedExt_ = extRegistry_.resolveFor(*prog);
            resolvedEpoch_ = extRegistry_.registryEpoch();
        }
    }
    const auto& a = game::api();
    void* player = nullptr;
    if (a.gGameEngine && *a.gGameEngine && a.getMainPlayer) {
        player = a.getMainPlayer(*a.gGameEngine);
    }
    const uint64_t playerHash = computePlayerStateHash(player);
    lastPlayerStateHash_ = playerHash;

    const uint64_t combinedVer = (progVer << 20) ^ cacheEpoch_.load(std::memory_order_acquire);
    const uint64_t extHash = extRegistry_.computeCombinedStateHash();
    const uint64_t stateHash = extHash ^ (playerHash * 0xBF58476D1CE4E5B9ULL);
    evalCache_.syncVersions(combinedVer, stateHash);

    // 每 10 秒定期输出一次游戏内评估性能汇总（仅当期间发生过评估时输出，零刷屏）
    if (now - lastPerfReportMs_ >= 10000) {
        lastPerfReportMs_ = now;
        if (perfCacheHits_ > 0 || perfCacheMisses_ > 0) {
            const uint64_t repHitsNow = replicaEvaluator_.cacheHits();
            const uint64_t repMatsNow = replicaEvaluator_.materializations();
            const double avgMissUs = perfCacheMisses_ > 0
                                         ? static_cast<double>(perfEvalTotalUs_) / static_cast<double>(perfCacheMisses_)
                                         : 0.0;
            const double avgInsts = perfCacheMisses_ > 0
                                        ? static_cast<double>(perfVmInstsTotal_) / static_cast<double>(perfCacheMisses_)
                                        : 0.0;
            const double avgReads = perfCacheMisses_ > 0
                                        ? static_cast<double>(perfStatReadsTotal_) / static_cast<double>(perfCacheMisses_)
                                        : 0.0;
            logf("[perf-10s] cacheHits=%llu cacheMiss=%llu avgMiss=%.1fus maxMiss=%lluus avgInsts=%.1f avgReads=%.1f replicaHits=+%llu replicaMats=+%llu",
                 static_cast<unsigned long long>(perfCacheHits_),
                 static_cast<unsigned long long>(perfCacheMisses_),
                 avgMissUs,
                 static_cast<unsigned long long>(perfEvalMaxUs_),
                 avgInsts, avgReads,
                 static_cast<unsigned long long>(repHitsNow - perfLastRepHits_),
                 static_cast<unsigned long long>(repMatsNow - perfLastRepMats_));
            perfCacheHits_ = 0;
            perfCacheMisses_ = 0;
            perfEvalTotalUs_ = 0;
            perfEvalMaxUs_ = 0;
            perfVmInstsTotal_ = 0;
            perfStatReadsTotal_ = 0;
            perfLastRepHits_ = repHitsNow;
            perfLastRepMats_ = repMatsNow;
        }
    }
}

void SuperFilterRuntime::recordEvaluation(uint32_t objId, const std::string& basePath, int32_t cls, const vm::FilterDecision& dec) {
    evalTotal_.fetch_add(1, std::memory_order_relaxed);
    if (dec.visibility == vm::VisibilityAction::SHOW) evalShow_.fetch_add(1, std::memory_order_relaxed);
    else if (dec.visibility == vm::VisibilityAction::HIDE) evalHide_.fetch_add(1, std::memory_order_relaxed);
    else evalVanilla_.fetch_add(1, std::memory_order_relaxed);

    const std::string name = shortBaseName(basePath);
    {
        std::lock_guard<std::mutex> lk(recentMu_);
        // 相同 objectId 刷新而非刷屏重复
        for (auto it = recentEvals_.begin(); it != recentEvals_.end(); ++it) {
            if (objId != 0 && it->objectId == objId) {
                recentEvals_.erase(it);
                break;
            }
        }
        RecentEvalEntry e;
        e.objectId = objId;
        e.baseName = name;
        e.classification = cls;
        e.matched = dec.matched;
        e.matchedRule = dec.matchedRule;
        e.visibility = dec.visibility;
        e.beam = dec.beam;
        e.minimap = dec.minimap;
        recentEvals_.push_front(std::move(e));
        if (recentEvals_.size() > 14) recentEvals_.pop_back();
    }

    const uint64_t n = loggedEvalCount_.fetch_add(1, std::memory_order_relaxed);
    if (n < 40 || (dec.matched && n < 200)) {
        logf("[eval] obj=%u base=%s cls=%d -> matched=%d rule=%u vis=%u beam=%u map=%u snd=%u",
             objId, name.c_str(), cls, dec.matched ? 1 : 0, dec.matchedRule,
             static_cast<unsigned>(dec.visibility), static_cast<unsigned>(dec.beam),
             static_cast<unsigned>(dec.minimap), static_cast<unsigned>(dec.sound));
    }
}

bool SuperFilterRuntime::evaluateItem(const void* item, vm::FilterDecision& outDecision) {
    if (!item || !isEnabled() || t_inEvaluateItem) return false;

    const auto& a = game::api();
    // 过滤器只过滤装备（Armor / Jewelry / Weapon / Shield / Offhand，即 GAME::ItemEquipment 子类）；
    // 设计图、任务物品、镶嵌物、附魔粉、药水、笔记、卷轴等非装备物品直接交回原版逻辑，绝不介入。
    if (!a.rttiItemEquipment || !game::isInstanceOf(item, a.rttiItemEquipment)) {
        return false;
    }

    std::shared_ptr<const vm::CompiledProgram> prog;
    std::shared_ptr<const vm::ResolvedExtTable> extTbl;
    {
        std::lock_guard<std::mutex> lk(mu_);
        prog = program_;
        extTbl = resolvedExt_;
    }
    if (!prog) return false;

    void* player = nullptr;
    if (a.gGameEngine && *a.gGameEngine && a.getMainPlayer) {
        player = a.getMainPlayer(*a.gGameEngine);
    }
    const uint64_t playerHash = computePlayerStateHash(player);
    if (playerHash != lastPlayerStateHash_) {
        lastPlayerStateHash_ = playerHash;
        evalCache_.clear();
    }

    const uint32_t objId = a.getObjectId ? a.getObjectId(item) : 0;
    if (objId != 0 && evalCache_.lookup(objId, outDecision)) {
        ++perfCacheHits_;
        return true;
    }

    const double t0 = qpcNowUs();
    const uint64_t repMatBefore = replicaEvaluator_.materializations();
    t_inEvaluateItem = true;
    replicaEvaluator_.bindPlayerContext(player, playerHash);
    game::GameItemInspector inspector(item, player);
    vm::VmExecStats vmStats{};
    outDecision = vm::executeProgram(*prog, extTbl.get(), inspector, &vmStats, &replicaEvaluator_);

    const int32_t cls = inspector.getClassification();
    const std::string basePath(inspector.getRecordPath(vm::RecordKind::BASE));
    t_inEvaluateItem = false;
    const uint64_t elapsedUs = static_cast<uint64_t>(std::max(0.0, qpcNowUs() - t0));
    const uint64_t repMatDelta = replicaEvaluator_.materializations() - repMatBefore;

    ++perfCacheMisses_;
    perfEvalTotalUs_ += elapsedUs;
    if (elapsedUs > perfEvalMaxUs_) perfEvalMaxUs_ = elapsedUs;
    perfVmInstsTotal_ += vmStats.instructionsExecuted;
    perfStatReadsTotal_ += vmStats.statReads;
    if (elapsedUs >= 500) {
        logf("[perf-slow] eval obj=%u base=%s cost=%lluus insts=%u statReads=%u replicaMats=%llu matched=%d rule=%u",
             objId, shortBaseName(basePath).c_str(),
             static_cast<unsigned long long>(elapsedUs),
             vmStats.instructionsExecuted, vmStats.statReads,
             static_cast<unsigned long long>(repMatDelta),
             outDecision.matched ? 1 : 0, outDecision.matchedRule);
    }

    if (objId != 0) {
        evalCache_.store(objId, outDecision);
    }
    recordEvaluation(objId, basePath, cls, outDecision);
    return true;
}

void SuperFilterRuntime::setEnabledFromUi(bool en) {
    enabled_.store(en, std::memory_order_release);
    cacheEpoch_.fetch_add(1, std::memory_order_release);
    std::lock_guard<std::mutex> lk(mu_);
    saveStateFileLocked();
    logf("[ui] 超级过滤开关切换为: %s", en ? "开启" : "关闭");
}

void SuperFilterRuntime::selectProfileFromUi(const std::string& profileName) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (profileName == activeProfile_) return;
        activeProfile_ = profileName;
        sfbinFileMtime_ = 0;
        saveStateFileLocked();
    }
    reloadActiveProfileIfChanged();
    logf("[ui] 切换规则方案: %s", profileName.c_str());
}

void SuperFilterRuntime::forceInvalidateCache() {
    cacheEpoch_.fetch_add(1, std::memory_order_release);
    logf("[ui] 手动刷新过滤评估缓存");
}

UiSnapshot SuperFilterRuntime::uiSnapshot() const {
    UiSnapshot snap;
    snap.enabled = enabled_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lk(mu_);
        snap.activeProfile = activeProfile_;
        snap.profiles = profileNames_;
        snap.programVersion = programVersion_;
        snap.ruleCount = program_ ? program_->ruleCount : 0;
        snap.statusText = statusText_;
    }
    snap.providers = extRegistry_.listProviderSummaries();
    snap.evalTotal = evalTotal_.load(std::memory_order_relaxed);
    snap.evalShow = evalShow_.load(std::memory_order_relaxed);
    snap.evalHide = evalHide_.load(std::memory_order_relaxed);
    snap.evalVanilla = evalVanilla_.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(recentMu_);
        snap.recentEvals.assign(recentEvals_.begin(), recentEvals_.end());
    }
    return snap;
}

void SuperFilterRuntime::initLootFilterBgTexture() {
    if (bgRenderTex_.load(std::memory_order_acquire) != nullptr) return;
    const auto& a = game::api();
    if (!a.gEngine || !*a.gEngine || !a.getGraphicsEngine || !a.loadTexture || !a.getTexture) return;
    void* gfx = a.getGraphicsEngine(*a.gEngine);
    if (!gfx) return;
    game::ScopedMsvcString path("ui/lootfilter/lootfilter_windowbackgroundimage.tex");
    const void* gtex = a.loadTexture(gfx, path.get());
    if (!gtex) return;
    const void* rtex = a.getTexture(gtex);
    if (rtex) {
        bgRenderTex_.store(rtex, std::memory_order_release);
        logf("[ui] 已锁定原版战利品过滤器背景 RenderTexture=%p", rtex);
    }
}

void SuperFilterRuntime::noteLootFilterPanelRendered(const game::GameRect& dstRect) {
    float scale = 1.0f;
    const auto& a = game::api();
    if (a.gEngine && *a.gEngine && a.getGraphicsEngine && a.getUIScaleFactor) {
        void* gfx = a.getGraphicsEngine(*a.gEngine);
        if (gfx) scale = a.getUIScaleFactor(gfx);
    }
    std::lock_guard<std::mutex> lk(panelMu_);
    panelState_.lastSeenFrame = presentFrame_.load(std::memory_order_acquire);
    panelState_.rect = dstRect;
    panelState_.uiScale = (scale > 0.1f && scale < 4.0f) ? scale : 1.0f;
}

bool SuperFilterRuntime::isLootFilterPanelVisibleNow(game::GameRect& outRect, float& outScale) const {
    const uint64_t cur = presentFrame_.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lk(panelMu_);
    if (panelState_.lastSeenFrame == 0 || cur > panelState_.lastSeenFrame + 1) return false;
    outRect = panelState_.rect;
    outScale = panelState_.uiScale;
    return outRect.w > 100.0f && outRect.h > 100.0f;
}

void SuperFilterRuntime::advancePresentFrame() {
    presentFrame_.fetch_add(1, std::memory_order_release);
}

void SuperFilterRuntime::onItemPickedUp(uint32_t objectId) {
    if (objectId == 0) return;
    evalCache_.erase(objectId);
    beamManager_.forgetItem(objectId);
}

}  // namespace gdsf
