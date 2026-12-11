#pragma once
// .gdsf v3 文本规则语言确定性格式化器与递归下降解析器（100% 纯 C++17）
// 单一事实来源：枚举与属性均直接读取 runtime_schema.cpp 与 gdsf_typechecker.cpp。

#include <string>
#include <vector>

#include "vm/gdsf_ast.h"

namespace gdsf {
namespace vm {

struct GdsfParseProfileResult {
    bool success = false;
    FilterProfileAst value;
    std::vector<std::string> errors;
};

struct GdsfParseRulesResult {
    bool success = false;
    std::vector<FilterRuleAst> value;
    std::vector<std::string> errors;
};

std::string formatProfileGdsf(const FilterProfileAst& profile, const CatalogExpandMap* catalog = nullptr);
std::string formatRuleGdsf(const FilterRuleAst& rule, const CatalogExpandMap* catalog = nullptr);

GdsfParseProfileResult parseProfileGdsf(
    const std::string& source,
    const CatalogExpandMap* catalog = nullptr,
    const std::string& defaultId = "default");

GdsfParseRulesResult parseRulesGdsf(
    const std::string& source,
    const CatalogExpandMap* catalog = nullptr);

}  // namespace vm
}  // namespace gdsf
