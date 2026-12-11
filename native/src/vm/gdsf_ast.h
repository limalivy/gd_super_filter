#pragma once
// GDSF 规则 AST 模型、词典轻量展开映射、Provider 清单与 JSON 互转（100% 纯 C++17）
// 与桌面端 RuleModels / Blockly AST JSON 格式完全对齐。

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "vm/mini_json.h"

namespace gdsf {
namespace vm {

struct RuleActionAst {
    int32_t visibility = 1;  // 0=vanilla, 1=show, 2=hide
    int32_t beam       = 0;
    int32_t minimap    = 0;
    int32_t sound      = 0;
    int32_t color      = 0;
};

struct ExprNodeAst {
    std::string kind = "const_bool";

    bool    boolVal  = false;
    int32_t intVal   = 0;
    float   floatVal = 0.0f;
    double  numVal   = 0.0;
    std::string strVal;
    bool hasStrVal = false;

    int32_t ctxSlot = 0;  // 0=item, 1=lambda elem
    std::string paramName;

    std::string op;
    std::shared_ptr<ExprNodeAst> left;
    std::shared_ptr<ExprNodeAst> right;
    std::shared_ptr<ExprNodeAst> child;
    std::vector<std::shared_ptr<ExprNodeAst>> children;

    int32_t flagId     = 0;
    int32_t recordKind = 0;
    std::vector<std::string> records;
    std::vector<std::string> refTokens;
    std::string displayLabel;

    int32_t attrType   = 0;
    int32_t mode       = 0;
    int32_t domain     = 0;
    int32_t combatType = 0;
    int32_t dmgType    = 1;
    int32_t skillType  = 0;
    int32_t isMod      = 0;
    int32_t field      = 0;

    int32_t scope       = 0;
    int32_t fromType    = 0;
    int32_t toType      = 0;
    int32_t augmentMode = 0;

    std::string providerId;
    std::string fnName;
    std::string returnType;
    std::vector<std::string> argTypes;
    std::vector<std::shared_ptr<ExprNodeAst>> args;
};

struct StmtNodeAst;

struct IfBranchAst {
    std::shared_ptr<ExprNodeAst> condition;
    std::vector<StmtNodeAst> body;
};

struct StmtNodeAst {
    std::string kind = "result";  // "if_chain" | "result"
    std::vector<IfBranchAst> branches;
    std::vector<StmtNodeAst> elseBody;
    bool hasElseBody = false;

    RuleActionAst action;
    bool hasAction = false;
    bool stopOnMatch = true;
};

struct FormulaDefAst {
    std::string name;
    std::string param = "e";
    std::shared_ptr<ExprNodeAst> body;
};

struct FilterRuleAst {
    std::string id;
    std::string name = "新规则";
    bool enabled = true;
    std::string author;
    std::string comment;
    std::string category = "general";  // "general" | "precision"

    std::string targetBaseRecord;
    std::string targetBaseName;

    std::vector<FormulaDefAst> formulas;
    std::vector<StmtNodeAst> statements;
    bool hasExplicitStatements = false;

    // 兼容旧版 v1 JSON 规则
    bool stopOnMatch = true;
    std::shared_ptr<ExprNodeAst> condition;
    RuleActionAst action;
    bool hasLegacyAction = false;

    bool isPrecision() const;
    std::vector<StmtNodeAst> getEffectiveStatements() const;
};

struct FilterProfileAst {
    int32_t schemaVersion = 2;
    std::string id = "default";
    std::string name = "默认方案";
    std::string description;
    int32_t fallbackMode = 0;  // 0=vanilla, 1=show, 2=hide
    std::vector<FilterRuleAst> rules;

    void sortPrecisionRulesCanonical();
};

// 轻量级词典展开/压缩映射（由桌面端从 ARZ/ARC 缓存导出，DLL 无需解析游戏压缩包）
struct CatalogExpandMap {
    // key: "kind:tagKey(lower)" -> 全部规范化完整 DBR 路径
    std::unordered_map<std::string, std::vector<std::string>> tagToPaths;
    // key: "kind:normDbrPath" -> 规范化 TagKey（prefix/suffix）或主记录路径（skill）
    std::unordered_map<std::string, std::string> pathToTag;
    // key: "kind:normDbrPath" -> 同组全部变体路径（用于 prefix/suffix/skill 路径查询反推同组）
    std::unordered_map<std::string, std::vector<std::string>> pathToGroup;
    // 可选人类可读名称（用于展示标签）
    std::unordered_map<std::string, std::string> pathToDisplayName;      // 不含等级
    std::unordered_map<std::string, std::string> pathToDisplayNameLevel; // 含等级

    bool empty() const {
        return tagToPaths.empty() && pathToTag.empty() && pathToDisplayName.empty();
    }

    static std::string toShortDbrPath(const std::string& fullPath, const std::string& kind = "base");
    static std::string expandShortDbrPath(const std::string& token, const std::string& kind = "base");

    std::vector<std::string> expandSemanticRef(const std::string& kind, const std::string& token) const;
    std::vector<std::string> compactToSemanticRefs(const std::string& kind, const std::vector<std::string>& recordPaths) const;
    std::string resolveDisplayName(const std::string& recordPath, bool includeLevel = true) const;
    std::string resolveGroupLabel(const std::vector<std::string>& recordPaths) const;
};

struct ProviderArgSpecAst {
    std::string name;
    std::string type = "int32";
};

struct ProviderFnSpecAst {
    std::string name;
    std::string returnType = "int32";
    std::vector<ProviderArgSpecAst> args;
};

struct ProviderManifestAst {
    std::string providerId;
    std::string displayName;
    std::vector<ProviderFnSpecAst> functions;
};

using ProviderMap = std::unordered_map<std::string, ProviderManifestAst>;  // key = lowercase providerId

// ---- 辅助工具 ----
std::string toLowerAsciiStr(const std::string& s);
std::string trimAsciiStr(const std::string& s);
uint8_t mapTypeNameToAbiByte(const std::string& typeName);

// ---- JSON 解析与序列化 ----
CatalogExpandMap parseCatalogExpandMapJson(const char* jsonUtf8);
ProviderMap buildDefaultStandardProviders();
void mergeProvidersFromJson(const char* jsonUtf8, ProviderMap& outProviders);

bool parseExprFromJson(const JVal& j, ExprNodeAst& out);
bool parseStmtFromJson(const JVal& j, StmtNodeAst& out);
bool parseRuleFromJson(const JVal& j, FilterRuleAst& out);
bool parseProfileFromJson(const JVal& j, FilterProfileAst& out);

void serializeExprToJson(const ExprNodeAst& node, std::string& out);
void serializeStmtToJson(const StmtNodeAst& stmt, std::string& out);
void serializeRuleToJson(const FilterRuleAst& rule, std::string& out);
void serializeProfileToJson(const FilterProfileAst& profile, std::string& out);

}  // namespace vm
}  // namespace gdsf
