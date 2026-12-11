#include "vm/gdsf_typechecker.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <vector>

#include "vm/runtime_schema.h"

namespace gdsf {
namespace vm {
namespace {

struct PropIndexEntry {
    std::string key;
    std::string valueType;
    PropBindingKind binding;
    uint32_t a = 0;
    uint32_t b = 0;
    uint32_t c = 0;
    std::string sig;
};

std::string bindingToSig(const PropDescriptor& p) {
    switch (p.binding) {
        case PropBindingKind::ITEM_CLASS:  return "item_class";
        case PropBindingKind::DROP_CLASS:  return "drop_class";
        case PropBindingKind::ITEM_TYPE:   return "item_type";
        case PropBindingKind::WEAPON_TYPE: return "weapon_type";
        case PropBindingKind::ITEM_LEVEL:  return "item_level";
        case PropBindingKind::REQ_LEVEL:   return "req_level";
        case PropBindingKind::FLAG:        return "flag:" + std::to_string(p.a);
        case PropBindingKind::CHAR_STAT:   return "char:" + std::to_string(p.a) + ":" + std::to_string(p.b);
        case PropBindingKind::COMBAT_STAT: return "combat:" + std::to_string(p.a) + ":" + std::to_string(p.b) + ":" + std::to_string(p.c);
        case PropBindingKind::SKILL_STAT:  return "skill_stat:" + std::to_string(p.a) + ":" + std::to_string(p.b);
        case PropBindingKind::SHIELD_STAT: return "shield:" + std::to_string(p.a);
        case PropBindingKind::PET_CHAR:    return "pet.char:" + std::to_string(p.a) + ":" + std::to_string(p.b);
        case PropBindingKind::PET_COMBAT:  return "pet.combat:" + std::to_string(p.a) + ":" + std::to_string(p.b) + ":" + std::to_string(p.c);
        case PropBindingKind::CONVERSION:  return "conv:" + std::to_string(p.a) + ":" + std::to_string(p.b) + ":" + std::to_string(p.c);
        case PropBindingKind::ALL_SKILLS:  return "skills.all";
        case PropBindingKind::RACIAL_DMG:  return "racial_dmg:" + std::to_string(p.a);
    }
    return "dyn:" + p.key;
}

ExprNodeAst makeExprFromProp(const PropIndexEntry& e) {
    ExprNodeAst n;
    switch (e.binding) {
        case PropBindingKind::ITEM_CLASS:  n.kind = "item_class"; break;
        case PropBindingKind::DROP_CLASS:  n.kind = "drop_class"; break;
        case PropBindingKind::ITEM_TYPE:   n.kind = "item_type"; break;
        case PropBindingKind::WEAPON_TYPE: n.kind = "weapon_type"; break;
        case PropBindingKind::ITEM_LEVEL:  n.kind = "item_level"; break;
        case PropBindingKind::REQ_LEVEL:   n.kind = "req_level"; break;
        case PropBindingKind::FLAG:
            n.kind = "has_flag";
            n.flagId = static_cast<int32_t>(e.a);
            break;
        case PropBindingKind::CHAR_STAT:
            n.kind = "char_stat";
            n.attrType = static_cast<int32_t>(e.a);
            n.mode = static_cast<int32_t>(e.b);
            break;
        case PropBindingKind::COMBAT_STAT:
            n.kind = "combat_stat";
            n.domain = static_cast<int32_t>(e.a);
            n.combatType = static_cast<int32_t>(e.b);
            n.dmgType = static_cast<int32_t>(e.c);
            break;
        case PropBindingKind::SKILL_STAT:
            n.kind = "skill_stat";
            n.skillType = static_cast<int32_t>(e.a);
            n.isMod = static_cast<int32_t>(e.b);
            break;
        case PropBindingKind::SHIELD_STAT:
            n.kind = "shield_stat";
            n.field = static_cast<int32_t>(e.a);
            break;
        case PropBindingKind::PET_CHAR:
            n.kind = "pet_char_stat";
            n.attrType = static_cast<int32_t>(e.a);
            n.mode = static_cast<int32_t>(e.b);
            break;
        case PropBindingKind::PET_COMBAT:
            n.kind = "pet_combat_stat";
            n.domain = static_cast<int32_t>(e.a);
            n.combatType = static_cast<int32_t>(e.b);
            n.dmgType = static_cast<int32_t>(e.c);
            break;
        case PropBindingKind::CONVERSION:
            n.kind = "conversion";
            n.scope = static_cast<int32_t>(e.a);
            n.fromType = static_cast<int32_t>(e.b);
            n.toType = static_cast<int32_t>(e.c);
            break;
        case PropBindingKind::ALL_SKILLS:
            n.kind = "skill_augment";
            n.augmentMode = 0;
            break;
        case PropBindingKind::RACIAL_DMG:
            n.kind = "prop_hash";
            n.strVal = e.key;
            n.hasStrVal = true;
            break;
    }
    return n;
}

struct PropRegistryCache {
    std::unordered_map<std::string, PropIndexEntry> byKey;
    std::unordered_map<std::string, std::string> bySig;
};

const PropRegistryCache& getPropRegistryCache() {
    static const PropRegistryCache cache = []() {
        PropRegistryCache c;
        for (const auto& p : getBuiltinPropDescriptors()) {
            if (p.key.empty()) continue;
            PropIndexEntry e;
            e.key = p.key;
            e.valueType = p.valueType.empty() ? "number" : p.valueType;
            e.binding = p.binding;
            e.a = p.a;
            e.b = p.b;
            e.c = p.c;
            e.sig = bindingToSig(p);
            if (c.bySig.find(e.sig) == c.bySig.end()) {
                c.bySig[e.sig] = e.key;
            }
            c.byKey[e.key] = std::move(e);
        }
        return c;
    }();
    return cache;
}

bool parseStrictInt(const std::string& s, int32_t& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    out = static_cast<int32_t>(v);
    return true;
}

std::vector<std::string> splitColon(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t pos = s.find(':', start);
        if (pos == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

bool tryParseParameterizedPropKey(const std::string& key, ExprNodeAst& outNode, std::string& outValType) {
    outNode = ExprNodeAst{};
    outValType = "number";
    const auto parts = splitColon(key);
    int32_t a = 0, b = 0, c = 0;

    if (parts.size() == 2 && parts[0] == "flag" && parseStrictInt(parts[1], a) && a >= 0 && a < 10) {
        outNode.kind = "has_flag";
        outNode.flagId = a;
        outValType = "bool";
        return true;
    }
    if (parts.size() == 3 && parts[0] == "char" &&
        parseStrictInt(parts[1], a) && parseStrictInt(parts[2], b) &&
        a >= 0 && a <= 255 && b >= 0 && b <= 2) {
        outNode.kind = "char_stat";
        outNode.attrType = a;
        outNode.mode = b;
        return true;
    }
    if (parts.size() == 4 && parts[0] == "combat" &&
        parseStrictInt(parts[1], a) && parseStrictInt(parts[2], b) && parseStrictInt(parts[3], c) &&
        a >= 0 && a < 13 && b >= 0 && b <= 255 && c >= 0 && c <= 2) {
        outNode.kind = "combat_stat";
        outNode.domain = a;
        outNode.combatType = b;
        outNode.dmgType = c;
        return true;
    }
    if (parts.size() == 3 && parts[0] == "skill_stat" &&
        parseStrictInt(parts[1], a) && parseStrictInt(parts[2], b) &&
        a >= 1 && a <= 4 && (b == 0 || b == 1)) {
        outNode.kind = "skill_stat";
        outNode.skillType = a;
        outNode.isMod = b;
        return true;
    }
    if (parts.size() == 2 && parts[0] == "shield" && parseStrictInt(parts[1], a) && a >= 0 && a < 4) {
        outNode.kind = "shield_stat";
        outNode.field = a;
        return true;
    }
    if (parts.size() == 3 && parts[0] == "pet.char" &&
        parseStrictInt(parts[1], a) && parseStrictInt(parts[2], b) &&
        a >= 0 && a <= 255 && b >= 0 && b <= 2) {
        outNode.kind = "pet_char_stat";
        outNode.attrType = a;
        outNode.mode = b;
        return true;
    }
    if (parts.size() == 4 && parts[0] == "pet.combat" &&
        parseStrictInt(parts[1], a) && parseStrictInt(parts[2], b) && parseStrictInt(parts[3], c) &&
        a >= 0 && a < 13 && b >= 0 && b <= 255 && c >= 0 && c <= 2) {
        outNode.kind = "pet_combat_stat";
        outNode.domain = a;
        outNode.combatType = b;
        outNode.dmgType = c;
        return true;
    }
    if (parts.size() == 3 && (parts[0] == "conv" || parts[0] == "pet.conv") &&
        parseStrictInt(parts[1], a) && parseStrictInt(parts[2], b) &&
        a >= 0 && a <= 255 && b >= 0 && b <= 255) {
        outNode.kind = "conversion";
        outNode.scope = (parts[0] == "pet.conv") ? 1 : 0;
        outNode.fromType = a;
        outNode.toType = b;
        return true;
    }
    return false;
}

int levenshteinDist(const std::string& a, const std::string& b) {
    const size_t n = a.size(), m = b.size();
    std::vector<int> dp(m + 1);
    for (size_t j = 0; j <= m; ++j) dp[j] = static_cast<int>(j);
    for (size_t i = 1; i <= n; ++i) {
        int prev = dp[0];
        dp[0] = static_cast<int>(i);
        for (size_t j = 1; j <= m; ++j) {
            const int tmp = dp[j];
            const int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            dp[j] = std::min({dp[j] + 1, dp[j - 1] + 1, prev + cost});
            prev = tmp;
        }
    }
    return dp[m];
}

bool isCompatibleType(GdsfValType actual, GdsfValType expected) {
    if (actual == GdsfValType::Error || expected == GdsfValType::Error) return true;
    if (actual == GdsfValType::AnyDynamic || expected == GdsfValType::AnyDynamic) return true;
    return actual == expected;
}

GdsfValType mapManifestType(const std::string& typeName) {
    const std::string t = toLowerAsciiStr(trimAsciiStr(typeName));
    if (t == "bool") return GdsfValType::Bool;
    if (t == "string" || t == "str") return GdsfValType::String;
    if (t == "collection") return GdsfValType::Collection;
    if (t == "int" || t == "int32" || t == "i32" ||
        t == "float" || t == "float32" || t == "f32" ||
        t == "float64" || t == "double" || t == "f64" || t == "number") {
        return GdsfValType::Number;
    }
    return GdsfValType::AnyDynamic;
}

void checkStatementsTypes(
    const std::vector<StmtNodeAst>& stmts,
    const std::unordered_map<std::string, const FormulaDefAst*>& formulaMap,
    const std::unordered_map<std::string, GdsfValType>& formulaTypes,
    const ProviderMap* providers,
    const std::function<void(const std::string&)>& addError) {
    for (const auto& st : stmts) {
        if (st.kind == "if_chain") {
            for (const auto& br : st.branches) {
                if (!br.condition) {
                    addError("if / else if 缺少条件表达式");
                } else {
                    const auto ct = checkExprType(br.condition.get(), &formulaMap, &formulaTypes, providers, false, nullptr, addError);
                    if (!isCompatibleType(ct, GdsfValType::Bool)) {
                        addError(std::string("if 条件表达式必须为布尔值(bool)，实际得到 ") + gdsfValTypeName(ct));
                    }
                }
                checkStatementsTypes(br.body, formulaMap, formulaTypes, providers, addError);
            }
            if (!st.elseBody.empty()) {
                checkStatementsTypes(st.elseBody, formulaMap, formulaTypes, providers, addError);
            }
        }
    }
}

}  // namespace

bool tryResolveItemPropKey(const std::string& rawKey, ExprNodeAst& outNode, std::string& outValueType) {
    const std::string key = trimAsciiStr(rawKey);
    if (key.empty()) return false;
    const auto& cache = getPropRegistryCache();
    auto it = cache.byKey.find(key);
    if (it != cache.byKey.end()) {
        outNode = makeExprFromProp(it->second);
        outValueType = it->second.valueType;
        return true;
    }
    if (tryParseParameterizedPropKey(key, outNode, outValueType)) {
        return true;
    }
    if (key.size() > 4 && key.compare(0, 4, "dyn:") == 0) {
        outNode = ExprNodeAst{};
        outNode.kind = "prop_hash";
        outNode.strVal = key.substr(4);
        outNode.hasStrVal = true;
        outValueType = "number";
        return true;
    }
    return false;
}

bool tryFormatExprAsItemPropKey(const ExprNodeAst& node, std::string& outKey) {
    const auto& cache = getPropRegistryCache();
    std::string sig;
    if (node.kind == "item_class") sig = "item_class";
    else if (node.kind == "drop_class") sig = "drop_class";
    else if (node.kind == "item_type") sig = "item_type";
    else if (node.kind == "weapon_type") sig = "weapon_type";
    else if (node.kind == "item_level") sig = "item_level";
    else if (node.kind == "req_level") sig = "req_level";
    else if (node.kind == "has_flag") sig = "flag:" + std::to_string(node.flagId);
    else if (node.kind == "char_stat") sig = "char:" + std::to_string(node.attrType) + ":" + std::to_string(node.mode);
    else if (node.kind == "combat_stat") sig = "combat:" + std::to_string(node.domain) + ":" + std::to_string(node.combatType) + ":" + std::to_string(node.dmgType);
    else if (node.kind == "skill_stat") sig = "skill_stat:" + std::to_string(node.skillType) + ":" + std::to_string(node.isMod);
    else if (node.kind == "shield_stat") sig = "shield:" + std::to_string(node.field);
    else if (node.kind == "pet_char_stat") sig = "pet.char:" + std::to_string(node.attrType) + ":" + std::to_string(node.mode);
    else if (node.kind == "pet_combat_stat") sig = "pet.combat:" + std::to_string(node.domain) + ":" + std::to_string(node.combatType) + ":" + std::to_string(node.dmgType);
    else if (node.kind == "conversion") sig = "conv:" + std::to_string(node.scope) + ":" + std::to_string(node.fromType) + ":" + std::to_string(node.toType);
    else if (node.kind == "skill_augment" && node.augmentMode == 0) sig = "skills.all";

    if (!sig.empty()) {
        auto it = cache.bySig.find(sig);
        if (it != cache.bySig.end()) {
            outKey = it->second;
            return true;
        }
    }

    if (node.kind == "has_flag") { outKey = "flag:" + std::to_string(node.flagId); return true; }
    if (node.kind == "char_stat") { outKey = "char:" + std::to_string(node.attrType) + ":" + std::to_string(node.mode); return true; }
    if (node.kind == "combat_stat") { outKey = "combat:" + std::to_string(node.domain) + ":" + std::to_string(node.combatType) + ":" + std::to_string(node.dmgType); return true; }
    if (node.kind == "skill_stat") { outKey = "skill_stat:" + std::to_string(node.skillType) + ":" + std::to_string(node.isMod); return true; }
    if (node.kind == "shield_stat") { outKey = "shield:" + std::to_string(node.field); return true; }
    if (node.kind == "pet_char_stat") { outKey = "pet.char:" + std::to_string(node.attrType) + ":" + std::to_string(node.mode); return true; }
    if (node.kind == "pet_combat_stat") { outKey = "pet.combat:" + std::to_string(node.domain) + ":" + std::to_string(node.combatType) + ":" + std::to_string(node.dmgType); return true; }
    if (node.kind == "conversion") {
        outKey = (node.scope == 1 ? "pet.conv:" : "conv:") + std::to_string(node.fromType) + ":" + std::to_string(node.toType);
        return true;
    }
    if (node.kind == "prop_hash") {
        if (!node.strVal.empty() && cache.byKey.find(node.strVal) != cache.byKey.end()) {
            outKey = node.strVal;
            return true;
        }
        outKey = "dyn:" + node.strVal;
        return true;
    }
    return false;
}

bool isSimpleDotPropPath(const std::string& key) {
    if (key.empty()) return false;
    bool segStart = true;
    for (unsigned char c : key) {
        if (c == '.') {
            if (segStart) return false;
            segStart = true;
            continue;
        }
        if (segStart) {
            if (!(std::isalpha(c) || c == '_')) return false;
            segStart = false;
        } else {
            if (!(std::isalnum(c) || c == '_')) return false;
        }
    }
    return !segStart;
}

std::string suggestSimilarItemPropKey(const std::string& unknownKey) {
    const std::string target = toLowerAsciiStr(trimAsciiStr(unknownKey));
    if (target.empty()) return {};
    const auto& cache = getPropRegistryCache();
    std::string best;
    int bestDist = 99999;
    for (const auto& kv : cache.byKey) {
        const int d = levenshteinDist(target, kv.first);
        if (d < bestDist || (d == bestDist && kv.first < best)) {
            bestDist = d;
            best = kv.first;
        }
    }
    return bestDist <= 4 ? best : std::string{};
}

const char* gdsfValTypeName(GdsfValType t) {
    switch (t) {
        case GdsfValType::Bool:       return "布尔值(bool)";
        case GdsfValType::Number:     return "数值(number)";
        case GdsfValType::String:     return "字符串(string)";
        case GdsfValType::Collection: return "集合(collection)";
        case GdsfValType::AnyDynamic: return "动态值";
        default:                      return "错误类型";
    }
}

void checkRuleTypes(
    const FilterRuleAst& rule,
    const ProviderMap* providers,
    const std::function<void(const std::string&)>& addError) {
    std::unordered_map<std::string, const FormulaDefAst*> formulaMap;
    std::unordered_map<std::string, GdsfValType> formulaTypes;

    for (const auto& f : rule.formulas) {
        if (trimAsciiStr(f.name).empty()) {
            addError("局部公式缺少名称");
            continue;
        }
        if (formulaMap.count(f.name)) {
            addError("局部公式 '" + f.name + "' 重复定义");
            continue;
        }
        formulaMap[f.name] = &f;
    }

    for (const auto& f : rule.formulas) {
        if (trimAsciiStr(f.name).empty()) continue;
        std::unordered_set<std::string> stack{f.name};
        formulaTypes[f.name] = checkExprType(f.body.get(), &formulaMap, &formulaTypes, providers, true, &stack, addError);
    }

    const auto effStmts = rule.getEffectiveStatements();
    checkStatementsTypes(effStmts, formulaMap, formulaTypes, providers, addError);
}

GdsfValType checkExprType(
    const ExprNodeAst* node,
    const std::unordered_map<std::string, const FormulaDefAst*>* formulaMap,
    const std::unordered_map<std::string, GdsfValType>* formulaTypes,
    const ProviderMap* providers,
    bool isLambda,
    std::unordered_set<std::string>* formulaStack,
    const std::function<void(const std::string&)>& addError) {
    if (!node) {
        addError("表达式为空");
        return GdsfValType::Error;
    }

    const std::string& k = node->kind;
    if (k == "const_bool" || k == "has_flag" || k == "record_in" || k == "ext_ready") {
        return GdsfValType::Bool;
    }
    if (k == "const_num" || k == "const_int" || k == "const_float" ||
        k == "item_class" || k == "drop_class" || k == "item_type" || k == "weapon_type" ||
        k == "item_level" || k == "req_level" ||
        k == "char_stat" || k == "combat_stat" || k == "skill_stat" || k == "shield_stat" ||
        k == "pet_char_stat" || k == "pet_combat_stat" || k == "conversion") {
        return GdsfValType::Number;
    }
    if (k == "skill_augment") {
        return node->augmentMode == 3 ? GdsfValType::Bool : GdsfValType::Number;
    }
    if (k == "const_str") {
        return GdsfValType::String;
    }
    if (k == "prop_hash") {
        ExprNodeAst dummy;
        std::string vt;
        if (!node->strVal.empty() && tryResolveItemPropKey(node->strVal, dummy, vt)) {
            if (vt == "bool") return GdsfValType::Bool;
            if (vt == "string") return GdsfValType::String;
            return GdsfValType::Number;
        }
        return GdsfValType::AnyDynamic;
    }
    if (k == "not") {
        const ExprNodeAst* ch = node->child ? node->child.get() : node->left.get();
        const auto ct = checkExprType(ch, formulaMap, formulaTypes, providers, isLambda, formulaStack, addError);
        if (!isCompatibleType(ct, GdsfValType::Bool)) {
            addError(std::string("逻辑取反 '!' 的操作数必须为布尔值(bool)，实际得到 ") + gdsfValTypeName(ct));
            return GdsfValType::Error;
        }
        return GdsfValType::Bool;
    }
    if (k == "and" || k == "or") {
        const char* sym = (k == "and") ? "&&" : "||";
        std::vector<const ExprNodeAst*> items;
        if (!node->children.empty()) {
            for (const auto& ch : node->children) items.push_back(ch.get());
        } else {
            if (node->left) items.push_back(node->left.get());
            if (node->right) items.push_back(node->right.get());
        }
        bool ok = true;
        for (const auto* ch : items) {
            const auto ct = checkExprType(ch, formulaMap, formulaTypes, providers, isLambda, formulaStack, addError);
            if (!isCompatibleType(ct, GdsfValType::Bool)) {
                addError(std::string("逻辑运算 '") + sym + "' 的操作数必须为布尔值(bool)，实际得到 " + gdsfValTypeName(ct));
                ok = false;
            }
        }
        return ok ? GdsfValType::Bool : GdsfValType::Error;
    }
    if (k == "neg") {
        const ExprNodeAst* ch = node->child ? node->child.get() : node->left.get();
        const auto ct = checkExprType(ch, formulaMap, formulaTypes, providers, isLambda, formulaStack, addError);
        if (!isCompatibleType(ct, GdsfValType::Number)) {
            addError(std::string("一元负号 '-' 只能作用于数值(number)，实际得到 ") + gdsfValTypeName(ct));
            return GdsfValType::Error;
        }
        return GdsfValType::Number;
    }
    if (k == "math") {
        const std::string op = toLowerAsciiStr(node->op.empty() ? "add" : node->op);
        const auto lt = checkExprType(node->left.get(), formulaMap, formulaTypes, providers, isLambda, formulaStack, addError);
        const auto rt = checkExprType(node->right.get(), formulaMap, formulaTypes, providers, isLambda, formulaStack, addError);
        bool ok = true;
        if (!isCompatibleType(lt, GdsfValType::Number)) {
            addError("数学运算 '" + op + "' 的左操作数必须为数值(number)，实际得到 " + gdsfValTypeName(lt));
            ok = false;
        }
        if (!isCompatibleType(rt, GdsfValType::Number)) {
            addError("数学运算 '" + op + "' 的右操作数必须为数值(number)，实际得到 " + gdsfValTypeName(rt));
            ok = false;
        }
        return ok ? GdsfValType::Number : GdsfValType::Error;
    }
    if (k == "cmp") {
        const std::string op = toLowerAsciiStr(node->op.empty() ? "eq" : node->op);
        const auto lt = checkExprType(node->left.get(), formulaMap, formulaTypes, providers, isLambda, formulaStack, addError);
        const auto rt = checkExprType(node->right.get(), formulaMap, formulaTypes, providers, isLambda, formulaStack, addError);
        if (lt == GdsfValType::Error || rt == GdsfValType::Error) return GdsfValType::Error;

        const bool isOrdering = (op == "gt" || op == ">" || op == "ge" || op == ">=" ||
                                 op == "lt" || op == "<" || op == "le" || op == "<=");
        if (isOrdering) {
            bool ok = true;
            if (!isCompatibleType(lt, GdsfValType::Number)) {
                addError("大小比较 '" + op + "' 的左侧必须为数值(number)，不能使用 " + gdsfValTypeName(lt));
                ok = false;
            }
            if (!isCompatibleType(rt, GdsfValType::Number)) {
                addError("大小比较 '" + op + "' 的右侧必须为数值(number)，不能使用 " + gdsfValTypeName(rt));
                ok = false;
            }
            return ok ? GdsfValType::Bool : GdsfValType::Error;
        }
        if (lt != GdsfValType::AnyDynamic && rt != GdsfValType::AnyDynamic && lt != rt) {
            addError(std::string("等值比较 '") + op + "' 左右两侧类型不匹配：" + gdsfValTypeName(lt) + " 不能与 " + gdsfValTypeName(rt) + " 直接比较");
            return GdsfValType::Error;
        }
        return GdsfValType::Bool;
    }
    if (k == "formula_call") {
        const std::string& fname = node->fnName;
        if (!formulaMap || formulaMap->find(fname) == formulaMap->end()) {
            addError("未定义的局部公式 '" + fname + "'");
            return GdsfValType::Error;
        }
        if (formulaTypes) {
            auto cit = formulaTypes->find(fname);
            if (cit != formulaTypes->end()) return cit->second;
        }
        std::unordered_set<std::string> localStack;
        auto* stk = formulaStack ? formulaStack : &localStack;
        if (!stk->insert(fname).second) {
            addError("局部公式 '" + fname + "' 存在递归调用，已禁止");
            return GdsfValType::Error;
        }
        const auto t = checkExprType(formulaMap->at(fname)->body.get(), formulaMap, formulaTypes, providers, true, stk, addError);
        stk->erase(fname);
        return t;
    }
    if (k == "agg_ext") {
        if (isLambda) {
            addError("禁止在聚合或局部公式内嵌套集合聚合");
            return GdsfValType::Error;
        }
        const std::string pid = trimAsciiStr(node->providerId);
        const std::string fn  = trimAsciiStr(node->fnName);
        const std::string aggOp = toLowerAsciiStr(node->op.empty() ? "all" : node->op);
        std::vector<GdsfValType> argValTypes;
        argValTypes.reserve(node->args.size());
        for (const auto& a : node->args) {
            argValTypes.push_back(checkExprType(a.get(), formulaMap, formulaTypes, providers, false, formulaStack, addError));
        }

        if (providers) {
            auto pit = providers->find(toLowerAsciiStr(pid));
            if (pit != providers->end()) {
                const ProviderFnSpecAst* spec = nullptr;
                for (const auto& f : pit->second.functions) {
                    if (f.name == fn) { spec = &f; break; }
                }
                if (spec) {
                    const auto specRet = mapManifestType(spec->returnType);
                    if (specRet != GdsfValType::Collection) {
                        addError("聚合 '" + aggOp + "_of' 只能作用于集合(collection)，但外部函数 " + pid + "." + fn + " 返回 " + gdsfValTypeName(specRet));
                        return GdsfValType::Error;
                    }
                    if (spec->args.size() != argValTypes.size()) {
                        addError("外部集合函数 " + pid + "." + fn + " 期望 " + std::to_string(spec->args.size()) +
                                 " 个参数，实际传入 " + std::to_string(argValTypes.size()) + " 个");
                    }
                    const size_t mn = std::min(spec->args.size(), argValTypes.size());
                    for (size_t i = 0; i < mn; ++i) {
                        const auto exp = mapManifestType(spec->args[i].type);
                        if (exp == GdsfValType::Collection) {
                            addError("外部集合函数 " + pid + "." + fn + " 第 " + std::to_string(i + 1) + " 个参数不能声明为集合(collection)");
                        } else if (!isCompatibleType(argValTypes[i], exp)) {
                            addError("外部集合函数 " + pid + "." + fn + " 第 " + std::to_string(i + 1) + " 个参数期望 " +
                                     gdsfValTypeName(exp) + "，实际传入 " + gdsfValTypeName(argValTypes[i]));
                        }
                    }
                }
            }
        }

        const auto lamType = checkExprType(node->child.get(), formulaMap, formulaTypes, providers, true, formulaStack, addError);
        const bool expectsBool = (aggOp == "all" || aggOp == "any" || aggOp == "count");
        const auto expectedLam = expectsBool ? GdsfValType::Bool : GdsfValType::Number;
        if (!isCompatibleType(lamType, expectedLam)) {
            addError("聚合 '" + aggOp + "_of' 的回调表达式必须返回 " + gdsfValTypeName(expectedLam) +
                     "，实际得到 " + gdsfValTypeName(lamType));
            return GdsfValType::Error;
        }

        if (node->right) {
            if (aggOp != "max" && aggOp != "min") {
                addError("仅 max_of / min_of 支持 default 默认值参数");
            }
            const auto defType = checkExprType(node->right.get(), formulaMap, formulaTypes, providers, false, formulaStack, addError);
            if (!isCompatibleType(defType, GdsfValType::Number)) {
                addError("聚合 '" + aggOp + "_of' 的 default 默认值必须为数值(number)，实际得到 " + gdsfValTypeName(defType));
                return GdsfValType::Error;
            }
        }
        return (aggOp == "all" || aggOp == "any") ? GdsfValType::Bool : GdsfValType::Number;
    }
    if (k == "ext_call") {
        const std::string pid = trimAsciiStr(node->providerId);
        const std::string fn  = trimAsciiStr(node->fnName);
        std::vector<GdsfValType> argValTypes;
        argValTypes.reserve(node->args.size());
        for (const auto& a : node->args) {
            argValTypes.push_back(checkExprType(a.get(), formulaMap, formulaTypes, providers, isLambda, formulaStack, addError));
        }

        if (providers) {
            auto pit = providers->find(toLowerAsciiStr(pid));
            if (pit != providers->end()) {
                const ProviderFnSpecAst* spec = nullptr;
                for (const auto& f : pit->second.functions) {
                    if (f.name == fn) { spec = &f; break; }
                }
                if (spec) {
                    const auto specRet = mapManifestType(spec->returnType);
                    if (specRet == GdsfValType::Collection) {
                        addError("外部集合函数 " + pid + "." + fn + " 不能作为标量直接调用，请配合 all_of/any_of/count_of/sum_of/max_of/min_of 使用");
                        return GdsfValType::Error;
                    }
                    if (spec->args.size() != argValTypes.size()) {
                        addError("外部函数 " + pid + "." + fn + " 期望 " + std::to_string(spec->args.size()) +
                                 " 个参数，实际传入 " + std::to_string(argValTypes.size()) + " 个");
                    }
                    const size_t mn = std::min(spec->args.size(), argValTypes.size());
                    for (size_t i = 0; i < mn; ++i) {
                        const auto exp = mapManifestType(spec->args[i].type);
                        if (exp == GdsfValType::Collection) {
                            addError("外部函数 " + pid + "." + fn + " 第 " + std::to_string(i + 1) + " 个参数不能声明为集合(collection)");
                        } else if (!isCompatibleType(argValTypes[i], exp)) {
                            addError("外部函数 " + pid + "." + fn + " 第 " + std::to_string(i + 1) + " 个参数期望 " +
                                     gdsfValTypeName(exp) + "，实际传入 " + gdsfValTypeName(argValTypes[i]));
                        }
                    }
                    return specRet;
                }
            }
        }
        if (!trimAsciiStr(node->returnType).empty()) {
            const auto explicitRet = mapManifestType(node->returnType);
            if (explicitRet == GdsfValType::Collection) {
                addError("外部集合函数 " + pid + "." + fn + " 不能作为标量直接调用，请配合 all_of/any_of/count_of/sum_of/max_of/min_of 使用");
                return GdsfValType::Error;
            }
            return explicitRet;
        }
        return GdsfValType::AnyDynamic;
    }

    addError("未知表达式节点类型 '" + k + "'");
    return GdsfValType::Error;
}

}  // namespace vm
}  // namespace gdsf
