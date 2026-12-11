// 构建期辅助工具：安全加载 GDSuperFilter.dll（验证零游戏注入副作用），导出权威 Schema JSON
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "gdsf_ext_abi.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: gdsf_schema_dump <GDSuperFilter.dll> <out_schema.json> [sample_provider.dll]\n");
        return 2;
    }

    HMODULE mod = LoadLibraryA(argv[1]);
    if (!mod) {
        std::fprintf(stderr, "[schema_dump] LoadLibrary failed (%lu): %s\n", GetLastError(), argv[1]);
        return 1;
    }

    auto isAttached = reinterpret_cast<GdsfIsGameAttachedFn>(
        reinterpret_cast<void*>(GetProcAddress(mod, "gdsf_is_game_attached")));
    if (!isAttached) {
        std::fprintf(stderr, "[schema_dump] missing gdsf_is_game_attached\n");
        return 1;
    }
    if (isAttached() != 0) {
        std::fprintf(stderr, "[schema_dump] FAIL: loading GDSuperFilter.dll in non-game process triggered game attach!\n");
        return 1;
    }

    auto getSchema = reinterpret_cast<GdsfGetSchemaJsonFn>(
        reinterpret_cast<void*>(GetProcAddress(mod, "gdsf_get_schema_json")));
    if (!getSchema) {
        std::fprintf(stderr, "[schema_dump] missing gdsf_get_schema_json\n");
        return 1;
    }

    uint32_t len = 0;
    const char* ptr = getSchema(&len);
    if (!ptr || len < 100) {
        std::fprintf(stderr, "[schema_dump] invalid schema json len=%u\n", len);
        return 1;
    }

    const std::string newContent(ptr, len);

    // 若目标文件已存在且内容完全一致则跳过覆写，避免破坏增量编译时间戳
    std::string oldContent;
    {
        std::ifstream ifs(argv[2], std::ios::binary);
        if (ifs) {
            oldContent.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        }
    }
    if (oldContent != newContent) {
        std::ofstream ofs(argv[2], std::ios::binary | std::ios::trunc);
        if (!ofs) {
            std::fprintf(stderr, "[schema_dump] cannot write: %s\n", argv[2]);
            return 1;
        }
        ofs.write(newContent.data(), static_cast<std::streamsize>(newContent.size()));
    }

    // 可选：端到端校验 gdsf_inspect_provider_dll_json
    if (argc >= 4) {
        auto inspectFn = reinterpret_cast<GdsfInspectProviderDllJsonFn>(
            reinterpret_cast<void*>(GetProcAddress(mod, "gdsf_inspect_provider_dll_json")));
        if (!inspectFn) {
            std::fprintf(stderr, "[schema_dump] missing gdsf_inspect_provider_dll_json\n");
            return 1;
        }
        int wn = MultiByteToWideChar(CP_UTF8, 0, argv[3], -1, nullptr, 0);
        std::wstring wpath(static_cast<size_t>(wn), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, argv[3], -1, &wpath[0], wn);
        uint32_t plen = 0;
        const int32_t qrc = inspectFn(wpath.c_str(), nullptr, 0, &plen);
        if (qrc != 1 || plen < 20) {
            std::fprintf(stderr, "[schema_dump] inspect provider query failed rc=%d len=%u\n", qrc, plen);
            return 1;
        }
        std::vector<char> pbuf(plen + 1, '\0');
        const int32_t rc = inspectFn(wpath.c_str(), pbuf.data(), static_cast<uint32_t>(pbuf.size()), &plen);
        if (rc != 0 || std::strstr(pbuf.data(), "\"sample_stash\"") == nullptr ||
            std::strstr(pbuf.data(), "\"same_base\"") == nullptr ||
            std::strstr(pbuf.data(), "\"collection\"") == nullptr) {
            std::fprintf(stderr, "[schema_dump] inspect provider unexpected json: %s\n", pbuf.data());
            return 1;
        }
        std::printf("[schema_dump] PASS: provider DLL self-description verified (%u bytes)\n", plen);
    }

    std::printf("[schema_dump] PASS: exported authoritative runtime schema (%u bytes, zero game attach)\n", len);
    FreeLibrary(mod);
    return 0;
}
