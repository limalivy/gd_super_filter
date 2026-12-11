#pragma once
// GDSF .sfbin v3 字节码编译器（100% 纯 C++17，零平台头依赖）
// 与 verifier.cpp / vm.cpp 共享同一份 sfbin_format.h 与 runtime_schema.cpp，
// 彻底消灭跨语言字节码漂移，并支持游戏内直接编译 .gdsf 热重载。

#include <cstdint>
#include <string>
#include <vector>

#include "vm/gdsf_ast.h"

namespace gdsf {
namespace vm {

struct GdsfCompileDiagnostic {
    bool isError = true;
    int32_t ruleIndex = -1;
    std::string ruleName;
    std::string message;
};

struct GdsfCompileOutput {
    bool success = false;
    std::vector<uint8_t> bytecode;
    int32_t enabledRuleCount = 0;
    int32_t precisionRuleCount = 0;
    int32_t generalRuleCount = 0;
    int32_t maxStackDepth = 0;
    int32_t recordSetCount = 0;
    int32_t extImportCount = 0;
    std::vector<GdsfCompileDiagnostic> errors;
    std::vector<GdsfCompileDiagnostic> warnings;
};

GdsfCompileOutput compileProfileAst(
    const FilterProfileAst& profile,
    const ProviderMap* extraProviders = nullptr,
    const CatalogExpandMap* catalog = nullptr);

GdsfCompileOutput compileGdsfText(
    const std::string& gdsfText,
    const ProviderMap* extraProviders = nullptr,
    const CatalogExpandMap* catalog = nullptr,
    const std::string& defaultId = "default");

std::string serializeCompileOutputJson(const GdsfCompileOutput& out);

}  // namespace vm
}  // namespace gdsf
