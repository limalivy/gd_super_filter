#pragma once
// GDSF 静态类型检查器与虚拟 item 属性键解析（100% 纯 C++17）
// 彻底取代 C# GdsfTypeChecker.cs 与 StatRegistry.cs，直接消费 runtime_schema.cpp 单一数据源。

#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "vm/gdsf_ast.h"

namespace gdsf {
namespace vm {

// ---- 虚拟 item Map 属性键解析/反格式化（单一数据源：getBuiltinPropDescriptors）----
bool tryResolveItemPropKey(const std::string& rawKey, ExprNodeAst& outNode, std::string& outValueType);
bool tryFormatExprAsItemPropKey(const ExprNodeAst& node, std::string& outKey);
bool isSimpleDotPropPath(const std::string& key);
std::string suggestSimilarItemPropKey(const std::string& unknownKey);

// ---- 严格静态类型系统 ----
enum class GdsfValType : uint8_t {
    Error = 0,
    Bool,
    Number,
    String,
    Collection,
    AnyDynamic,
};

const char* gdsfValTypeName(GdsfValType t);

void checkRuleTypes(
    const FilterRuleAst& rule,
    const ProviderMap* providers,
    const std::function<void(const std::string&)>& addError);

GdsfValType checkExprType(
    const ExprNodeAst* node,
    const std::unordered_map<std::string, const FormulaDefAst*>* formulaMap,
    const std::unordered_map<std::string, GdsfValType>* formulaTypes,
    const ProviderMap* providers,
    bool isLambda,
    std::unordered_set<std::string>* formulaStack,
    const std::function<void(const std::string&)>& addError);

}  // namespace vm
}  // namespace gdsf
