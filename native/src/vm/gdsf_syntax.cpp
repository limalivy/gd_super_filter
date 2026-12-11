#include "vm/gdsf_syntax.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <unordered_map>

#include "vm/gdsf_typechecker.h"
#include "vm/runtime_schema.h"
#include "vm/sfbin_format.h"

namespace gdsf {
namespace vm {
namespace {

// ==================== Formatter 辅助 ====================

void indent(std::string& sb, int level) {
    for (int i = 0; i < level; ++i) sb += "  ";
}

std::string quoteGdsf(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

std::string formatGdsfNumber(double d) {
    if (!std::isfinite(d) || d == 0.0) return "0";
    const double tr = std::trunc(d);
    if (tr == d && std::fabs(d) < 9e15) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(tr));
        return std::string(buf);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g", d);
    return std::string(buf);
}

const char* recordKindToName(int32_t kind) {
    switch (kind) {
        case 0: return "base";
        case 1: return "prefix";
        case 2: return "suffix";
        case 3: return "set";
        case 4: return "ascendant";
        default: return "prefix";
    }
}

int32_t nameToRecordKind(const std::string& name) {
    if (name == "base") return 0;
    if (name == "prefix") return 1;
    if (name == "suffix") return 2;
    if (name == "set") return 3;
    if (name == "ascendant") return 4;
    return -1;
}

std::vector<std::string> getCanonicalRefTokens(
    const ExprNodeAst& node, const std::string& kindName, const CatalogExpandMap* catalog) {
    if (catalog && !catalog->empty() && !node.records.empty()) {
        auto compacted = catalog->compactToSemanticRefs(kindName, node.records);
        if (!compacted.empty()) return compacted;
    }
    if (!node.refTokens.empty()) {
        std::set<std::string> uniq;
        for (const auto& t : node.refTokens) {
            const std::string tr = trimAsciiStr(t);
            if (!tr.empty()) uniq.insert(tr);
        }
        return std::vector<std::string>(uniq.begin(), uniq.end());
    }
    if (!node.records.empty()) {
        std::set<std::string> uniq;
        for (const auto& p : node.records) {
            const std::string tr = trimAsciiStr(p);
            if (!tr.empty()) uniq.insert(CatalogExpandMap::toShortDbrPath(tr, kindName));
        }
        return std::vector<std::string>(uniq.begin(), uniq.end());
    }
    return {};
}

std::string tryFormatEnumLiteralForPeer(const ExprNodeAst& candidateLiteral, const ExprNodeAst& peerExpr) {
    const char* enumName = nullptr;
    if (peerExpr.kind == "item_class" || peerExpr.kind == "drop_class") enumName = "quality";
    else if (peerExpr.kind == "item_type") enumName = "item_type";
    else if (peerExpr.kind == "weapon_type") enumName = "weapon_type";
    if (!enumName) return {};

    bool hasInt = false;
    int32_t intVal = 0;
    if (candidateLiteral.kind == "const_int") {
        hasInt = true;
        intVal = candidateLiteral.intVal;
    } else if (candidateLiteral.kind == "const_num" && std::isfinite(candidateLiteral.numVal)) {
        const double tr = std::trunc(candidateLiteral.numVal);
        if (tr == candidateLiteral.numVal && candidateLiteral.numVal >= -2147483648.0 && candidateLiteral.numVal <= 2147483647.0) {
            hasInt = true;
            intVal = static_cast<int32_t>(tr);
        }
    }
    if (!hasInt) return {};
    return getSchemaEnumKeyword(enumName, intVal);
}

std::vector<const ExprNodeAst*> collectLogicChildren(const ExprNodeAst& node) {
    std::vector<const ExprNodeAst*> list;
    if (!node.children.empty()) {
        for (const auto& c : node.children) {
            if (c) list.push_back(c.get());
        }
    } else {
        if (node.left) list.push_back(node.left.get());
        if (node.right) list.push_back(node.right.get());
    }
    return list;
}

void appendExpr(std::string& sb, const ExprNodeAst* node, int parentPrec,
                const CatalogExpandMap* catalog, const std::string& elemParam) {
    if (!node) {
        sb += "true";
        return;
    }
    const std::string ctxName = (node->ctxSlot == 1 && !elemParam.empty()) ? elemParam : "item";

    std::string itemKey;
    if (tryFormatExprAsItemPropKey(*node, itemKey)) {
        if (isSimpleDotPropPath(itemKey)) {
            sb += ctxName;
            sb.push_back('.');
            sb += itemKey;
        } else {
            sb += ctxName;
            sb.push_back('[');
            sb += quoteGdsf(itemKey);
            sb.push_back(']');
        }
        return;
    }

    const std::string& k = node->kind;
    if (k == "const_bool") {
        sb += node->boolVal ? "true" : "false";
        return;
    }
    if (k == "const_num") {
        if (node->numVal < 0 && parentPrec >= 6) {
            sb.push_back('(');
            sb += formatGdsfNumber(node->numVal);
            sb.push_back(')');
        } else {
            sb += formatGdsfNumber(node->numVal);
        }
        return;
    }
    if (k == "const_int") {
        if (node->intVal < 0 && parentPrec >= 6) {
            sb.push_back('(');
            sb += std::to_string(node->intVal);
            sb.push_back(')');
        } else {
            sb += std::to_string(node->intVal);
        }
        return;
    }
    if (k == "const_float") {
        if (node->floatVal < 0 && parentPrec >= 6) {
            sb.push_back('(');
            sb += formatGdsfNumber(node->floatVal);
            sb.push_back(')');
        } else {
            sb += formatGdsfNumber(node->floatVal);
        }
        return;
    }
    if (k == "const_str") {
        sb += quoteGdsf(node->strVal);
        return;
    }
    if (k == "or" || k == "and") {
        const bool isOr = (k == "or");
        const int prec = isOr ? 1 : 2;
        const char* op = isOr ? " || " : " && ";
        const auto items = collectLogicChildren(*node);
        if (items.empty()) {
            sb += isOr ? "false" : "true";
            return;
        }
        const bool wrap = (prec < parentPrec && items.size() > 1);
        if (wrap) sb.push_back('(');
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) sb += op;
            appendExpr(sb, items[i], prec, catalog, elemParam);
        }
        if (wrap) sb.push_back(')');
        return;
    }
    if (k == "not") {
        const int prec = 6;
        const bool wrap = (prec < parentPrec);
        if (wrap) sb.push_back('(');
        sb.push_back('!');
        const ExprNodeAst* ch = node->child ? node->child.get() : node->left.get();
        ExprNodeAst fallbackFalse;
        fallbackFalse.kind = "const_bool";
        fallbackFalse.boolVal = false;
        appendExpr(sb, ch ? ch : &fallbackFalse, prec, catalog, elemParam);
        if (wrap) sb.push_back(')');
        return;
    }
    if (k == "neg") {
        const int prec = 6;
        const bool wrap = (prec < parentPrec);
        if (wrap) sb.push_back('(');
        sb.push_back('-');
        const ExprNodeAst* ch = node->child ? node->child.get() : node->left.get();
        ExprNodeAst fallbackZero;
        fallbackZero.kind = "const_num";
        fallbackZero.numVal = 0.0;
        appendExpr(sb, ch ? ch : &fallbackZero, prec, catalog, elemParam);
        if (wrap) sb.push_back(')');
        return;
    }
    if (k == "cmp") {
        const int prec = 3;
        const std::string opLower = toLowerAsciiStr(node->op.empty() ? "eq" : node->op);
        const char* sym = "==";
        if (opLower == "ne" || opLower == "!=") sym = "!=";
        else if (opLower == "ge" || opLower == ">=") sym = ">=";
        else if (opLower == "gt" || opLower == ">") sym = ">";
        else if (opLower == "le" || opLower == "<=") sym = "<=";
        else if (opLower == "lt" || opLower == "<") sym = "<";

        ExprNodeAst fallbackZero;
        fallbackZero.kind = "const_num";
        fallbackZero.numVal = 0.0;
        const ExprNodeAst* leftNode = node->left ? node->left.get() : &fallbackZero;
        const ExprNodeAst* rightNode = node->right ? node->right.get() : &fallbackZero;
        const bool wrap = (prec < parentPrec);
        if (wrap) sb.push_back('(');

        const std::string leftKw = tryFormatEnumLiteralForPeer(*leftNode, *rightNode);
        if (!leftKw.empty()) sb += leftKw;
        else appendExpr(sb, leftNode, prec + 1, catalog, elemParam);

        sb.push_back(' ');
        sb += sym;
        sb.push_back(' ');

        const std::string rightKw = tryFormatEnumLiteralForPeer(*rightNode, *leftNode);
        if (!rightKw.empty()) sb += rightKw;
        else appendExpr(sb, rightNode, prec + 1, catalog, elemParam);

        if (wrap) sb.push_back(')');
        return;
    }
    if (k == "math") {
        const std::string mop = toLowerAsciiStr(node->op.empty() ? "add" : node->op);
        ExprNodeAst fallbackZero;
        fallbackZero.kind = "const_num";
        fallbackZero.numVal = 0.0;
        const ExprNodeAst* ln = node->left ? node->left.get() : &fallbackZero;
        const ExprNodeAst* rn = node->right ? node->right.get() : &fallbackZero;
        if (mop == "min" || mop == "max") {
            sb += mop;
            sb.push_back('(');
            appendExpr(sb, ln, 0, catalog, elemParam);
            sb += ", ";
            appendExpr(sb, rn, 0, catalog, elemParam);
            sb.push_back(')');
            return;
        }
        const bool isMulDiv = (mop == "mul" || mop == "*" || mop == "div" || mop == "/");
        const int prec = isMulDiv ? 5 : 4;
        const char* sym = " + ";
        if (mop == "sub" || mop == "-") sym = " - ";
        else if (mop == "mul" || mop == "*") sym = " * ";
        else if (mop == "div" || mop == "/") sym = " / ";

        const bool wrap = (prec < parentPrec);
        if (wrap) sb.push_back('(');
        appendExpr(sb, ln, prec, catalog, elemParam);
        sb += sym;
        // IEEE-754 不满足结合律，右操作数严格 +1 保留显式分组括号
        appendExpr(sb, rn, prec + 1, catalog, elemParam);
        if (wrap) sb.push_back(')');
        return;
    }
    if (k == "record_in") {
        const std::string kindName = recordKindToName(node->recordKind);
        const auto tokens = getCanonicalRefTokens(*node, kindName, catalog);
        const int prec = 3;
        const bool wrap = (prec < parentPrec);
        if (wrap) sb.push_back('(');
        if (tokens.empty()) {
            sb += "false";
        } else if (tokens.size() == 1) {
            sb += ctxName + "." + kindName + " == " + kindName + "(" + quoteGdsf(tokens[0]) + ")";
        } else {
            sb += ctxName + "." + kindName + " in [";
            for (size_t i = 0; i < tokens.size(); ++i) {
                if (i > 0) sb += ", ";
                sb += kindName + "(" + quoteGdsf(tokens[i]) + ")";
            }
            sb.push_back(']');
        }
        if (wrap) sb.push_back(')');
        return;
    }
    if (k == "skill_augment") {
        const char* fnName = (node->augmentMode == 1) ? "mastery" : (node->augmentMode == 3 ? "has_skill_mod" : "skill");
        const std::string kindName = (node->augmentMode == 1) ? "mastery" : "skill";
        const auto tokens = getCanonicalRefTokens(*node, kindName, catalog);
        sb += fnName;
        sb.push_back('(');
        if (tokens.size() == 1) {
            sb += quoteGdsf(tokens[0]);
        } else {
            sb.push_back('[');
            for (size_t i = 0; i < tokens.size(); ++i) {
                if (i > 0) sb += ", ";
                sb += quoteGdsf(tokens[i]);
            }
            sb.push_back(']');
        }
        sb.push_back(')');
        return;
    }
    if (k == "formula_call") {
        sb += node->fnName + "(" + ctxName + ")";
        return;
    }
    if (k == "agg_ext") {
        const std::string opLower = toLowerAsciiStr(node->op.empty() ? "all" : node->op);
        const char* aggFn = "all_of";
        if (opLower == "any") aggFn = "any_of";
        else if (opLower == "count") aggFn = "count_of";
        else if (opLower == "sum") aggFn = "sum_of";
        else if (opLower == "max") aggFn = "max_of";
        else if (opLower == "min") aggFn = "min_of";

        const std::string lamParam = trimAsciiStr(node->paramName).empty() ? "x" : node->paramName;
        sb += aggFn;
        sb += "(ext." + node->providerId + "." + node->fnName + "(";
        for (size_t i = 0; i < node->args.size(); ++i) {
            if (i > 0) sb += ", ";
            appendExpr(sb, node->args[i].get(), 0, catalog, elemParam);
        }
        sb += "), " + lamParam + " => ";
        ExprNodeAst fallbackTrue;
        fallbackTrue.kind = "const_bool";
        fallbackTrue.boolVal = true;
        appendExpr(sb, node->child ? node->child.get() : &fallbackTrue, 0, catalog, lamParam);
        if (node->right) {
            sb += ", default: ";
            appendExpr(sb, node->right.get(), 0, catalog, elemParam);
        }
        sb.push_back(')');
        return;
    }
    if (k == "ext_ready") {
        sb += "ext_ready(" + quoteGdsf(node->providerId) + ")";
        return;
    }
    if (k == "ext_call") {
        sb += "ext." + node->providerId + "." + node->fnName + "(";
        for (size_t i = 0; i < node->args.size(); ++i) {
            if (i > 0) sb += ", ";
            appendExpr(sb, node->args[i].get(), 0, catalog, elemParam);
        }
        sb.push_back(')');
        return;
    }

    sb += "false";
}

void appendAction(std::string& sb, const RuleActionAst& act) {
    const char* fn = (act.visibility == 1) ? "show" : (act.visibility == 2 ? "hide" : "vanilla");
    sb += fn;
    sb.push_back('(');
    std::vector<std::string> args;
    if (act.beam > 0) {
        std::string kw = getSchemaEnumKeyword("beam", act.beam);
        args.push_back("beam: " + (kw.empty() ? std::to_string(act.beam) : kw));
    }
    if (act.minimap > 0) {
        std::string kw = getSchemaEnumKeyword("minimap", act.minimap);
        args.push_back("map: " + (kw.empty() ? std::to_string(act.minimap) : kw));
    }
    if (act.sound > 0) {
        std::string kw = getSchemaEnumKeyword("sound", act.sound);
        args.push_back("sound: " + (kw.empty() ? std::to_string(act.sound) : kw));
    }
    if (act.color != 0) {
        args.push_back("color: " + std::to_string(act.color));
    }
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) sb += ", ";
        sb += args[i];
    }
    sb.push_back(')');
}

void appendStatements(std::string& sb, const std::vector<StmtNodeAst>& stmts, int level, const CatalogExpandMap* catalog) {
    for (const auto& st : stmts) {
        if (st.kind == "result") {
            indent(sb, level);
            appendAction(sb, st.hasAction ? st.action : RuleActionAst{1, 0, 0, 0, 0});
            sb.push_back('\n');
        } else if (st.kind == "if_chain") {
            const bool hasElse = !st.elseBody.empty();
            if (st.branches.empty()) {
                if (hasElse) appendStatements(sb, st.elseBody, level, catalog);
                continue;
            }
            for (size_t i = 0; i < st.branches.size(); ++i) {
                const auto& br = st.branches[i];
                if (i == 0) {
                    indent(sb, level);
                    sb += "if ";
                } else {
                    sb += " else if ";
                }
                ExprNodeAst fallbackTrue;
                fallbackTrue.kind = "const_bool";
                fallbackTrue.boolVal = true;
                appendExpr(sb, br.condition ? br.condition.get() : &fallbackTrue, 0, catalog, "");
                sb += " {\n";
                appendStatements(sb, br.body, level + 1, catalog);
                indent(sb, level);
                sb.push_back('}');
            }
            if (hasElse) {
                sb += " else {\n";
                appendStatements(sb, st.elseBody, level + 1, catalog);
                indent(sb, level);
                sb.push_back('}');
            }
            sb.push_back('\n');
        }
    }
}

void appendRule(std::string& sb, const FilterRuleAst& rule, const CatalogExpandMap* catalog) {
    if (!rule.enabled) sb += "disabled ";
    if (rule.isPrecision()) {
        const std::string shortBase = CatalogExpandMap::toShortDbrPath(rule.targetBaseRecord, "base");
        sb += "precision " + quoteGdsf(rule.name) + " @base(" + quoteGdsf(shortBase) + ")";
    } else {
        sb += "rule " + quoteGdsf(rule.name);
    }
    const std::string authorTrim = trimAsciiStr(rule.author);
    if (!authorTrim.empty()) sb += " @author(" + quoteGdsf(authorTrim) + ")";
    if (!trimAsciiStr(rule.comment).empty()) sb += " @comment(" + quoteGdsf(trimAsciiStr(rule.comment)) + ")";

    sb += " {\n";
    for (const auto& f : rule.formulas) {
        const std::string param = trimAsciiStr(f.param).empty() ? "e" : f.param;
        indent(sb, 1);
        sb += "let " + f.name + "(" + param + ") = ";
        appendExpr(sb, f.body.get(), 0, catalog, param);
        sb.push_back('\n');
    }
    const auto stmts = rule.getEffectiveStatements();
    appendStatements(sb, stmts, 1, catalog);
    sb += "}\n";
}

// ==================== Lexer & Parser ====================

enum class TokKind {
    Eof, Ident, String, Number,
    LBrace, RBrace, LParen, RParen, LBracket, RBracket,
    Comma, Colon, Dot, At, Assign, FatArrow,
    AndAnd, OrOr, Bang,
    EqEq, Ne, Ge, Gt, Le, Lt,
    Plus, Minus, Star, Slash,
};

struct Token {
    TokKind kind = TokKind::Eof;
    std::string text;
    int line = 1;
    int col = 1;
};

std::string preprocessInput(const std::string& raw) {
    if (raw.empty()) return {};
    std::string sb;
    sb.reserve(raw.size());
    size_t i = 0;
    const size_t n = raw.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        // 剥离 UTF-8 零宽字符 U+200B/200C/200D (E2 80 8B..8D) 与 BOM U+FEFF (EF BB BF)
        if (i + 2 < n && c == 0xE2 && static_cast<unsigned char>(raw[i + 1]) == 0x80) {
            const unsigned char c2 = static_cast<unsigned char>(raw[i + 2]);
            if (c2 == 0x8B || c2 == 0x8C || c2 == 0x8D) {
                i += 3;
                continue;
            }
        }
        if (i + 2 < n && c == 0xEF && static_cast<unsigned char>(raw[i + 1]) == 0xBB &&
            static_cast<unsigned char>(raw[i + 2]) == 0xBF) {
            i += 3;
            continue;
        }
        if (c == '\r') {
            ++i;
            continue;
        }
        sb.push_back(static_cast<char>(c));
        ++i;
    }

    std::string s = trimAsciiStr(sb);
    if (s.size() >= 3 && s.compare(0, 3, "```") == 0) {
        const size_t firstNl = s.find('\n');
        if (firstNl != std::string::npos) {
            s = s.substr(firstNl + 1);
            const size_t lastFence = s.rfind("```");
            if (lastFence != std::string::npos) {
                s = s.substr(0, lastFence);
            }
            s = trimAsciiStr(s);
        }
    }
    return s;
}

bool matchUtf8Seq(const std::string& s, size_t pos, unsigned char b0, unsigned char b1, unsigned char b2) {
    return pos + 2 < s.size() &&
           static_cast<unsigned char>(s[pos]) == b0 &&
           static_cast<unsigned char>(s[pos + 1]) == b1 &&
           static_cast<unsigned char>(s[pos + 2]) == b2;
}

std::vector<Token> tokenize(const std::string& s, std::vector<std::string>& errors) {
    std::vector<Token> list;
    list.reserve(64);
    size_t i = 0;
    const size_t n = s.size();
    int line = 1, col = 1;

    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == ' ' || c == '\t') { ++i; ++col; continue; }
        if (c == '\n') { ++i; ++line; col = 1; continue; }

        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n && s[i] != '\n') { ++i; ++col; }
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2; col += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) {
                if (s[i] == '\n') { ++line; col = 1; } else ++col;
                ++i;
            }
            if (i + 1 < n) { i += 2; col += 2; }
            continue;
        }

        const int startCol = col;

        // 字符串：支持 ASCII " 与全角中文引号 “ (E2 80 9C) / ” (E2 80 9D)
        const bool isLeftCurlyQuote = matchUtf8Seq(s, i, 0xE2, 0x80, 0x9C);
        if (c == '"' || isLeftCurlyQuote) {
            i += isLeftCurlyQuote ? 3 : 1;
            ++col;
            std::string val;
            bool closed = false;
            while (i < n) {
                if (s[i] == '"') {
                    ++i; ++col; closed = true; break;
                }
                if (isLeftCurlyQuote && matchUtf8Seq(s, i, 0xE2, 0x80, 0x9D)) {
                    i += 3; ++col; closed = true; break;
                }
                if (s[i] == '\\' && i + 1 < n) {
                    ++i; ++col;
                    const char esc = s[i++];
                    ++col;
                    switch (esc) {
                        case 'n':  val.push_back('\n'); break;
                        case 'r':  val.push_back('\r'); break;
                        case 't':  val.push_back('\t'); break;
                        case '"':  val.push_back('"'); break;
                        case '\\': val.push_back('\\'); break;
                        default:   val.push_back(esc); break;
                    }
                    continue;
                }
                if (s[i] == '\n') { ++line; col = 1; } else ++col;
                val.push_back(s[i++]);
            }
            if (!closed) {
                errors.push_back("[行 " + std::to_string(line) + ", 列 " + std::to_string(startCol) + "] 字符串字面量未闭合");
            }
            list.push_back(Token{TokKind::String, std::move(val), line, startCol});
            continue;
        }

        // 数字
        if (std::isdigit(c)) {
            const size_t start = i;
            while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++col; }
            if (i + 1 < n && s[i] == '.' && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
                ++i; ++col;
                while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++col; }
            }
            if (i < n && (s[i] == 'e' || s[i] == 'E')) {
                size_t expPos = i + 1;
                if (expPos < n && (s[expPos] == '+' || s[expPos] == '-')) ++expPos;
                if (expPos < n && std::isdigit(static_cast<unsigned char>(s[expPos]))) {
                    col += static_cast<int>(expPos - i);
                    i = expPos;
                    while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++col; }
                }
            }
            list.push_back(Token{TokKind::Number, s.substr(start, i - start), line, startCol});
            continue;
        }

        // 全角标点容错：（） ， ：
        if (matchUtf8Seq(s, i, 0xEF, 0xBC, 0x88)) { list.push_back(Token{TokKind::LParen, "（", line, startCol}); i += 3; ++col; continue; }
        if (matchUtf8Seq(s, i, 0xEF, 0xBC, 0x89)) { list.push_back(Token{TokKind::RParen, "）", line, startCol}); i += 3; ++col; continue; }
        if (matchUtf8Seq(s, i, 0xEF, 0xBC, 0x8C)) { list.push_back(Token{TokKind::Comma,  "，", line, startCol}); i += 3; ++col; continue; }
        if (matchUtf8Seq(s, i, 0xEF, 0xBC, 0x9A)) { list.push_back(Token{TokKind::Colon,  "：", line, startCol}); i += 3; ++col; continue; }

        // 标识符（ASCII 字母/下划线，兼容中文/UTF-8 标识符）
        if (std::isalpha(c) || c == '_' || c >= 0x80) {
            const size_t start = i;
            while (i < n) {
                const unsigned char ch = static_cast<unsigned char>(s[i]);
                if (matchUtf8Seq(s, i, 0xEF, 0xBC, 0x88) || matchUtf8Seq(s, i, 0xEF, 0xBC, 0x89) ||
                    matchUtf8Seq(s, i, 0xEF, 0xBC, 0x8C) || matchUtf8Seq(s, i, 0xEF, 0xBC, 0x9A) ||
                    matchUtf8Seq(s, i, 0xE2, 0x80, 0x9C) || matchUtf8Seq(s, i, 0xE2, 0x80, 0x9D)) {
                    break;
                }
                if (std::isalnum(ch) || ch == '_' || ch >= 0x80) {
                    ++i; ++col;
                } else {
                    break;
                }
            }
            list.push_back(Token{TokKind::Ident, s.substr(start, i - start), line, startCol});
            continue;
        }

        // 双字符运算符
        if (i + 1 < n) {
            const char c0 = s[i], c1 = s[i + 1];
            bool matched2 = true;
            TokKind tk2 = TokKind::Eof;
            if (c0 == '&' && c1 == '&') tk2 = TokKind::AndAnd;
            else if (c0 == '|' && c1 == '|') tk2 = TokKind::OrOr;
            else if (c0 == '=' && c1 == '=') tk2 = TokKind::EqEq;
            else if (c0 == '!' && c1 == '=') tk2 = TokKind::Ne;
            else if (c0 == '>' && c1 == '=') tk2 = TokKind::Ge;
            else if (c0 == '<' && c1 == '=') tk2 = TokKind::Le;
            else if (c0 == '=' && c1 == '>') tk2 = TokKind::FatArrow;
            else matched2 = false;
            if (matched2) {
                list.push_back(Token{tk2, s.substr(i, 2), line, startCol});
                i += 2; col += 2;
                continue;
            }
        }

        // 单字符运算符
        bool matched1 = true;
        TokKind tk1 = TokKind::Eof;
        switch (s[i]) {
            case '{': tk1 = TokKind::LBrace; break;
            case '}': tk1 = TokKind::RBrace; break;
            case '(': tk1 = TokKind::LParen; break;
            case ')': tk1 = TokKind::RParen; break;
            case '[': tk1 = TokKind::LBracket; break;
            case ']': tk1 = TokKind::RBracket; break;
            case ',': tk1 = TokKind::Comma; break;
            case ':': tk1 = TokKind::Colon; break;
            case '.': tk1 = TokKind::Dot; break;
            case '@': tk1 = TokKind::At; break;
            case '=': tk1 = TokKind::Assign; break;
            case '!': tk1 = TokKind::Bang; break;
            case '>': tk1 = TokKind::Gt; break;
            case '<': tk1 = TokKind::Lt; break;
            case '+': tk1 = TokKind::Plus; break;
            case '-': tk1 = TokKind::Minus; break;
            case '*': tk1 = TokKind::Star; break;
            case '/': tk1 = TokKind::Slash; break;
            default: matched1 = false; break;
        }
        if (matched1) {
            list.push_back(Token{tk1, std::string(1, s[i]), line, startCol});
            ++i; ++col;
            continue;
        }

        errors.push_back("[行 " + std::to_string(line) + ", 列 " + std::to_string(startCol) + "] 非法字符 '" + std::string(1, s[i]) + "'");
        ++i; ++col;
    }

    list.push_back(Token{TokKind::Eof, "<EOF>", line, col});
    return list;
}

std::string nextRuleId(bool isPrecision) {
    static std::atomic<uint64_t> g_seq{1};
    const uint64_t n = g_seq.fetch_add(1, std::memory_order_relaxed);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s%08llx", isPrecision ? "prec_" : "gen_", static_cast<unsigned long long>(n));
    return std::string(buf);
}

class GdsfParser {
public:
    GdsfParser(const std::string& input, const CatalogExpandMap* catalog, std::vector<std::string>& errors)
        : catalog_(catalog), errors_(errors), tokens_(tokenize(input, errors)) {}

    FilterProfileAst parseProfileFile(const std::string& defaultId) {
        FilterProfileAst profile;
        profile.schemaVersion = 2;
        profile.id = defaultId;
        profile.name = defaultId;
        profile.fallbackMode = 0;

        if (matchIdent("profile")) {
            profile.name = expect(TokKind::String, "方案名称字符串").text;
            expect(TokKind::LBrace, "'{'");
            while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
                const Token key = expect(TokKind::Ident, "方案属性名");
                expect(TokKind::Colon, "':'");
                if (key.text == "fallback") {
                    const Token val = expect(TokKind::Ident, "fallback 模式 (vanilla|show|hide)");
                    const int32_t idx = findSchemaEnumIdByKeyword("visibility", val.text);
                    if (idx < 0) error(val, "未知 fallback 模式 '" + val.text + "'（仅支持 vanilla / show / hide）");
                    else profile.fallbackMode = idx;
                } else if (key.text == "desc") {
                    profile.description = expect(TokKind::String, "描述字符串").text;
                } else {
                    error(key, "未知的 profile 属性 '" + key.text + "'");
                    advance();
                }
                match(TokKind::Comma);
            }
            expect(TokKind::RBrace, "'}'");
        }

        while (peek().kind != TokKind::Eof) {
            const size_t before = pos_;
            FilterRuleAst rule;
            if (parseRule(rule)) {
                profile.rules.push_back(std::move(rule));
            }
            if (pos_ == before) advance();
        }
        return profile;
    }

    std::vector<FilterRuleAst> parseRuleList() {
        auto p = parseProfileFile("imported");
        return p.rules;
    }

private:
    const CatalogExpandMap* catalog_ = nullptr;
    std::vector<std::string>& errors_;
    std::vector<Token> tokens_;
    std::unordered_map<std::string, FormulaDefAst> ruleFormulas_;
    std::string activeElemParam_;
    bool insideLambda_ = false;
    size_t pos_ = 0;

    const Token& peek(int offset = 0) const {
        const int64_t idx = static_cast<int64_t>(pos_) + offset;
        if (idx >= 0 && static_cast<size_t>(idx) < tokens_.size()) return tokens_[static_cast<size_t>(idx)];
        return tokens_.back();
    }

    Token advance() {
        Token t = peek();
        if (pos_ + 1 < tokens_.size()) ++pos_;
        return t;
    }

    bool match(TokKind kind) {
        if (peek().kind == kind) { advance(); return true; }
        return false;
    }

    bool matchIdent(const char* word) {
        if (peek().kind == TokKind::Ident && peek().text == word) {
            advance();
            return true;
        }
        return false;
    }

    Token expect(TokKind kind, const char* desc) {
        Token t = peek();
        if (t.kind == kind) return advance();
        error(t, std::string("期望 ") + desc + "，实际遇到 '" + t.text + "'");
        return t;
    }

    void error(const Token& t, const std::string& msg) {
        errors_.push_back("[行 " + std::to_string(t.line) + ", 列 " + std::to_string(t.col) + "] " + msg);
    }

    bool parseRule(FilterRuleAst& rule) {
        bool enabled = true;
        if (matchIdent("disabled")) enabled = false;

        bool isPrecision = false;
        if (matchIdent("precision")) isPrecision = true;
        else if (matchIdent("rule")) isPrecision = false;
        else {
            error(peek(), "期望规则声明 'precision' 或 'rule'，实际遇到 '" + peek().text + "'");
            return false;
        }

        const std::string name = expect(TokKind::String, "规则名称字符串").text;
        rule = FilterRuleAst{};
        rule.id = nextRuleId(isPrecision);
        rule.name = name;
        rule.enabled = enabled;
        rule.category = isPrecision ? "precision" : "general";
        rule.hasExplicitStatements = true;

        bool hasBase = false, hasAuthor = false, hasComment = false;
        while (match(TokKind::At)) {
            const Token attr = expect(TokKind::Ident, "注解名 (base/author/comment)");
            expect(TokKind::LParen, "'('");
            const Token valTok = expect(TokKind::String, "注解字符串值");
            expect(TokKind::RParen, "')'");

            if (attr.text == "base") {
                if (!isPrecision) error(attr, "通用过滤器禁止使用 @base(...)，请改用 precision 规则");
                else if (hasBase) error(attr, "一条精准规则只能指定一个 @base(...)");
                else {
                    hasBase = true;
                    const std::string fullBase = CatalogExpandMap::expandShortDbrPath(valTok.text, "base");
                    rule.targetBaseRecord = fullBase;
                    if (catalog_ && !catalog_->empty()) {
                        rule.targetBaseName = catalog_->resolveDisplayName(fullBase, true);
                    }
                }
            } else if (attr.text == "author") {
                if (hasAuthor) error(attr, "一条规则只允许一个 @author(...)");
                else { hasAuthor = true; rule.author = trimAsciiStr(valTok.text); }
            } else if (attr.text == "comment") {
                if (hasComment) error(attr, "一条规则只允许一个 @comment(...)");
                else { hasComment = true; rule.comment = valTok.text; }
            } else {
                error(attr, "未知规则注解 '@" + attr.text + "'");
            }
        }

        if (isPrecision && !hasBase) {
            error(peek(), "精准规则 '" + name + "' 必须包含 @base(\"...\") 底材声明");
        }

        ruleFormulas_.clear();
        std::vector<FormulaDefAst> formulas;
        rule.statements = parseBlock(true, &formulas);
        rule.formulas = std::move(formulas);
        ruleFormulas_.clear();
        return true;
    }

    std::vector<StmtNodeAst> parseBlock(bool allowLet = false, std::vector<FormulaDefAst>* formulasOut = nullptr) {
        std::vector<StmtNodeAst> stmts;
        expect(TokKind::LBrace, "'{'");
        while (peek().kind != TokKind::RBrace && peek().kind != TokKind::Eof) {
            const size_t before = pos_;
            if (allowLet && matchIdent("let")) {
                FormulaDefAst f;
                if (parseLetFormula(f) && formulasOut) formulasOut->push_back(std::move(f));
            } else {
                StmtNodeAst st;
                if (parseStmt(st)) stmts.push_back(std::move(st));
            }
            if (pos_ == before) advance();
        }
        expect(TokKind::RBrace, "'}'");
        return stmts;
    }

    bool parseLetFormula(FormulaDefAst& out) {
        const Token nameTok = expect(TokKind::Ident, "公式名");
        expect(TokKind::LParen, "'('");
        const Token paramTok = expect(TokKind::Ident, "公式参数名");
        expect(TokKind::RParen, "')'");
        expect(TokKind::Assign, "'='");

        if (ruleFormulas_.count(nameTok.text)) {
            error(nameTok, "公式 '" + nameTok.text + "' 重复定义");
        }
        if (paramTok.text == "item") {
            error(paramTok, "公式参数名不能与关键字 'item' 重名");
        }

        const std::string prevParam = activeElemParam_;
        const bool prevLambda = insideLambda_;
        activeElemParam_ = paramTok.text;
        insideLambda_ = true;
        auto body = parseExpr();
        activeElemParam_ = prevParam;
        insideLambda_ = prevLambda;

        out.name = nameTok.text;
        out.param = paramTok.text;
        out.body = body;
        ruleFormulas_[out.name] = out;
        return true;
    }

    bool parseStmt(StmtNodeAst& out) {
        if (matchIdent("if")) {
            out = StmtNodeAst{};
            out.kind = "if_chain";
            IfBranchAst b0;
            b0.condition = parseExpr();
            b0.body = parseBlock();
            out.branches.push_back(std::move(b0));

            while (matchIdent("else")) {
                if (matchIdent("if")) {
                    IfBranchAst bi;
                    bi.condition = parseExpr();
                    bi.body = parseBlock();
                    out.branches.push_back(std::move(bi));
                } else {
                    out.elseBody = parseBlock();
                    out.hasElseBody = true;
                    break;
                }
            }
            return true;
        }

        const Token t = peek();
        if (t.kind == TokKind::Ident && (t.text == "show" || t.text == "hide" || t.text == "vanilla")) {
            advance();
            RuleActionAst act;
            act.visibility = (t.text == "show") ? 1 : (t.text == "hide" ? 2 : 0);
            expect(TokKind::LParen, "'('");
            if (peek().kind != TokKind::RParen) {
                while (true) {
                    const Token argName = expect(TokKind::Ident, "动作参数名 (beam/map/sound/color)");
                    expect(TokKind::Colon, "':'");
                    if (argName.text == "beam") act.beam = parseEnumOrInt("beam", "beam");
                    else if (argName.text == "map") act.minimap = parseEnumOrInt("minimap", "map");
                    else if (argName.text == "sound") act.sound = parseEnumOrInt("sound", "sound");
                    else if (argName.text == "color") act.color = expectInt();
                    else {
                        error(argName, "未知动作参数 '" + argName.text + "'");
                        advance();
                    }
                    if (!match(TokKind::Comma)) break;
                    if (peek().kind == TokKind::RParen) break;
                }
            }
            expect(TokKind::RParen, "')'");
            out = StmtNodeAst{};
            out.kind = "result";
            out.action = act;
            out.hasAction = true;
            out.stopOnMatch = true;
            return true;
        }

        error(t, "期望语句 'if' / 'show' / 'hide' / 'vanilla'，实际遇到 '" + t.text + "'");
        return false;
    }

    int32_t parseEnumOrInt(const char* enumName, const char* fieldName) {
        const Token t = peek();
        if (t.kind == TokKind::Number) {
            char* end = nullptr;
            long n = std::strtol(t.text.c_str(), &end, 10);
            if (end && *end == '\0') {
                advance();
                if (!isValidSchemaEnumId(enumName, static_cast<int32_t>(n))) {
                    error(t, std::string(fieldName) + " 数值 " + std::to_string(n) + " 不在运行库 Schema 合法枚举范围内");
                }
                return static_cast<int32_t>(n);
            }
        }
        const Token id = expect(TokKind::Ident, (std::string(fieldName) + " 枚举名").c_str());
        const int32_t matched = findSchemaEnumIdByKeyword(enumName, id.text);
        if (matched < 0) {
            std::string valid;
            for (const auto& opt : getSchemaIntEnum(enumName)) {
                if (opt.keyword.empty()) continue;
                if (!valid.empty()) valid += ", ";
                valid += opt.keyword;
            }
            error(id, std::string("未知 ") + fieldName + " 枚举 '" + id.text + "'（合法值：" + valid + "）");
            return 0;
        }
        return matched;
    }

    int32_t expectInt() {
        const Token t = expect(TokKind::Number, "整数");
        return static_cast<int32_t>(std::strtol(t.text.c_str(), nullptr, 10));
    }

    std::shared_ptr<ExprNodeAst> parseExpr() { return parseOr(); }

    std::shared_ptr<ExprNodeAst> parseOr() {
        auto first = parseAnd();
        if (peek().kind != TokKind::OrOr) return first;
        auto node = std::make_shared<ExprNodeAst>();
        node->kind = "or";
        node->children.push_back(std::move(first));
        while (match(TokKind::OrOr)) node->children.push_back(parseAnd());
        return node;
    }

    std::shared_ptr<ExprNodeAst> parseAnd() {
        auto first = parseCmp();
        if (peek().kind != TokKind::AndAnd) return first;
        auto node = std::make_shared<ExprNodeAst>();
        node->kind = "and";
        node->children.push_back(std::move(first));
        while (match(TokKind::AndAnd)) node->children.push_back(parseCmp());
        return node;
    }

    std::shared_ptr<ExprNodeAst> parseCmp() {
        int32_t ctxSlot = 0, recKind = -1;
        std::string kindName;
        if (tryParseRecordTarget(ctxSlot, recKind, kindName)) {
            if (match(TokKind::EqEq)) {
                const std::string tok = parseSingleRecordRef(kindName);
                return buildRecordInNode(ctxSlot, recKind, kindName, {tok});
            }
            if (match(TokKind::Ne)) {
                const std::string tok = parseSingleRecordRef(kindName);
                auto notNode = std::make_shared<ExprNodeAst>();
                notNode->kind = "not";
                notNode->child = buildRecordInNode(ctxSlot, recKind, kindName, {tok});
                return notNode;
            }
            if (matchIdent("in")) {
                auto tokens = parseRecordRefList(kindName);
                return buildRecordInNode(ctxSlot, recKind, kindName, tokens);
            }
            error(peek(), "记录属性 '" + kindName + "' 仅支持 '=='、'!=' 或 'in [...]' 匹配");
            auto f = std::make_shared<ExprNodeAst>();
            f->kind = "const_bool";
            f->boolVal = false;
            return f;
        }

        auto left = parseAdd();
        const Token t = peek();
        const char* op = nullptr;
        switch (t.kind) {
            case TokKind::EqEq: op = "eq"; break;
            case TokKind::Ne:   op = "ne"; break;
            case TokKind::Ge:   op = "ge"; break;
            case TokKind::Gt:   op = "gt"; break;
            case TokKind::Le:   op = "le"; break;
            case TokKind::Lt:   op = "lt"; break;
            default: break;
        }
        if (!op) return left;
        advance();
        auto right = parseAdd();
        auto node = std::make_shared<ExprNodeAst>();
        node->kind = "cmp";
        node->op = op;
        node->left = std::move(left);
        node->right = std::move(right);
        return node;
    }

    bool tryParseRecordTarget(int32_t& ctxSlot, int32_t& recKind, std::string& kindName) {
        const Token& t0 = peek(0);
        if (t0.kind != TokKind::Ident) return false;
        const bool isItem = (t0.text == "item");
        const bool isElem = !isItem && !activeElemParam_.empty() && (t0.text == activeElemParam_);
        if (!isItem && !isElem) return false;

        ctxSlot = isElem ? 1 : 0;
        if (peek(1).kind == TokKind::Dot && peek(2).kind == TokKind::Ident) {
            const int32_t k = nameToRecordKind(peek(2).text);
            if (k >= 1 && k <= 4) {
                kindName = peek(2).text;
                recKind = k;
                advance(); advance(); advance();
                return true;
            }
            if (k == 0) {
                error(peek(2), "禁止在条件表达式中使用 .base，请改用精准规则头部 @base(\"...\")");
                advance(); advance(); advance();
                recKind = 0;
                kindName = "base";
                return true;
            }
        }
        if (peek(1).kind == TokKind::LBracket && peek(2).kind == TokKind::String && peek(3).kind == TokKind::RBracket) {
            const int32_t k = nameToRecordKind(peek(2).text);
            if (k >= 1 && k <= 4) {
                kindName = peek(2).text;
                recKind = k;
                advance(); advance(); advance(); advance();
                return true;
            }
        }
        return false;
    }

    std::string parseSingleRecordRef(const std::string& expectedKind) {
        const Token t = peek();
        if (t.kind == TokKind::Ident && t.text == expectedKind) {
            advance();
            expect(TokKind::LParen, "'('");
            std::string val = expect(TokKind::String, (expectedKind + " 语义键字符串").c_str()).text;
            expect(TokKind::RParen, "')'");
            return val;
        }
        if (t.kind == TokKind::String) {
            advance();
            return t.text;
        }
        error(t, "期望 " + expectedKind + "(\"...\")，实际遇到 '" + t.text + "'");
        return {};
    }

    std::vector<std::string> parseRecordRefList(const std::string& expectedKind) {
        std::vector<std::string> list;
        if (match(TokKind::LBracket)) {
            if (peek().kind != TokKind::RBracket) {
                while (true) {
                    const std::string tok = parseSingleRecordRef(expectedKind);
                    if (!trimAsciiStr(tok).empty()) list.push_back(tok);
                    if (!match(TokKind::Comma)) break;
                    if (peek().kind == TokKind::RBracket) break;
                }
            }
            expect(TokKind::RBracket, "']'");
            return list;
        }
        const std::string single = parseSingleRecordRef(expectedKind);
        if (!trimAsciiStr(single).empty()) list.push_back(single);
        return list;
    }

    std::shared_ptr<ExprNodeAst> buildRecordInNode(
        int32_t ctxSlot, int32_t recKind, const std::string& kindName, const std::vector<std::string>& tokens) {
        std::vector<std::string> expanded;
        std::set<std::string> seen;
        for (const auto& tok : tokens) {
            const auto paths = (catalog_ && !catalog_->empty())
                                   ? catalog_->expandSemanticRef(kindName, tok)
                                   : std::vector<std::string>{CatalogExpandMap::expandShortDbrPath(tok, kindName)};
            for (const auto& p : paths) {
                if (!p.empty() && seen.insert(p).second) expanded.push_back(p);
            }
        }
        auto n = std::make_shared<ExprNodeAst>();
        n->kind = "record_in";
        n->ctxSlot = ctxSlot;
        n->recordKind = recKind;
        n->records = expanded;
        n->refTokens = tokens;
        if (catalog_ && !catalog_->empty()) {
            n->displayLabel = catalog_->resolveGroupLabel(expanded);
        } else {
            for (size_t i = 0; i < tokens.size(); ++i) {
                if (i > 0) n->displayLabel += ", ";
                n->displayLabel += tokens[i];
            }
        }
        return n;
    }

    std::shared_ptr<ExprNodeAst> parseAdd() {
        auto left = parseMul();
        while (peek().kind == TokKind::Plus || peek().kind == TokKind::Minus) {
            const char* op = (advance().kind == TokKind::Plus) ? "add" : "sub";
            auto right = parseMul();
            auto node = std::make_shared<ExprNodeAst>();
            node->kind = "math";
            node->op = op;
            node->left = std::move(left);
            node->right = std::move(right);
            left = std::move(node);
        }
        return left;
    }

    std::shared_ptr<ExprNodeAst> parseMul() {
        auto left = parseUnary();
        while (peek().kind == TokKind::Star || peek().kind == TokKind::Slash) {
            const char* op = (advance().kind == TokKind::Star) ? "mul" : "div";
            auto right = parseUnary();
            auto node = std::make_shared<ExprNodeAst>();
            node->kind = "math";
            node->op = op;
            node->left = std::move(left);
            node->right = std::move(right);
            left = std::move(node);
        }
        return left;
    }

    std::shared_ptr<ExprNodeAst> parseUnary() {
        if (match(TokKind::Bang)) {
            auto n = std::make_shared<ExprNodeAst>();
            n->kind = "not";
            n->child = parseUnary();
            return n;
        }
        if (match(TokKind::Minus)) {
            if (peek().kind == TokKind::Number) {
                const Token num = advance();
                char* end = nullptr;
                const double d = std::strtod(num.text.c_str(), &end);
                auto n = std::make_shared<ExprNodeAst>();
                n->kind = "const_num";
                if (!end || *end != '\0' || !std::isfinite(d)) {
                    error(num, "非法或超出范围的数值常量 '-" + num.text + "'");
                    n->numVal = 0.0;
                } else {
                    n->numVal = -d;
                }
                return n;
            }
            auto n = std::make_shared<ExprNodeAst>();
            n->kind = "neg";
            n->child = parseUnary();
            return n;
        }
        return parsePrimary();
    }

    std::shared_ptr<ExprNodeAst> parsePrimary() {
        const Token t = peek();
        if (match(TokKind::LParen)) {
            auto inner = parseExpr();
            expect(TokKind::RParen, "')'");
            return inner;
        }
        if (t.kind == TokKind::Number) {
            advance();
            char* end = nullptr;
            const double d = std::strtod(t.text.c_str(), &end);
            auto n = std::make_shared<ExprNodeAst>();
            n->kind = "const_num";
            if (!end || *end != '\0' || !std::isfinite(d)) {
                error(t, "非法或超出范围的数值常量 '" + t.text + "'");
                n->numVal = 0.0;
            } else {
                n->numVal = d;
            }
            return n;
        }
        if (t.kind == TokKind::String) {
            advance();
            auto n = std::make_shared<ExprNodeAst>();
            n->kind = "const_str";
            n->strVal = t.text;
            n->hasStrVal = true;
            return n;
        }
        if (t.kind == TokKind::Ident) {
            if (t.text == "true" || t.text == "false") {
                advance();
                auto n = std::make_shared<ExprNodeAst>();
                n->kind = "const_bool";
                n->boolVal = (t.text == "true");
                return n;
            }
            if (t.text == "item") return parseItemAccess(0);
            if (!activeElemParam_.empty() && t.text == activeElemParam_) return parseItemAccess(1);

            if (t.text == "all_of" || t.text == "any_of" || t.text == "count_of" ||
                t.text == "sum_of" || t.text == "max_of" || t.text == "min_of") {
                return parseAggregateCall();
            }
            if (t.text == "min" || t.text == "max") {
                advance();
                expect(TokKind::LParen, "'('");
                auto a = parseExpr();
                expect(TokKind::Comma, "','");
                auto b = parseExpr();
                expect(TokKind::RParen, "')'");
                auto n = std::make_shared<ExprNodeAst>();
                n->kind = "math";
                n->op = t.text;
                n->left = std::move(a);
                n->right = std::move(b);
                return n;
            }
            if (t.text == "mastery" || t.text == "skill" || t.text == "has_skill_mod") {
                advance();
                const int32_t augMode = (t.text == "mastery") ? 1 : (t.text == "skill" ? 2 : 3);
                const std::string kindName = (augMode == 1) ? "mastery" : "skill";
                expect(TokKind::LParen, "'('");
                std::vector<std::string> tokens;
                if (match(TokKind::LBracket)) {
                    if (peek().kind != TokKind::RBracket) {
                        while (true) {
                            tokens.push_back(expect(TokKind::String, "技能/专精短路径").text);
                            if (!match(TokKind::Comma)) break;
                            if (peek().kind == TokKind::RBracket) break;
                        }
                    }
                    expect(TokKind::RBracket, "']'");
                } else {
                    tokens.push_back(expect(TokKind::String, "技能/专精短路径").text);
                }
                expect(TokKind::RParen, "')'");

                std::vector<std::string> expanded;
                std::set<std::string> seen;
                for (const auto& tok : tokens) {
                    const auto paths = (catalog_ && !catalog_->empty())
                                           ? catalog_->expandSemanticRef(kindName, tok)
                                           : std::vector<std::string>{CatalogExpandMap::expandShortDbrPath(tok, kindName)};
                    for (const auto& p : paths) {
                        if (!p.empty() && seen.insert(p).second) expanded.push_back(p);
                    }
                }
                auto n = std::make_shared<ExprNodeAst>();
                n->kind = "skill_augment";
                n->augmentMode = augMode;
                n->records = expanded;
                n->refTokens = tokens;
                if (catalog_ && !catalog_->empty()) {
                    n->displayLabel = catalog_->resolveGroupLabel(expanded);
                } else {
                    for (size_t i = 0; i < tokens.size(); ++i) {
                        if (i > 0) n->displayLabel += ", ";
                        n->displayLabel += tokens[i];
                    }
                }
                return n;
            }
            if (t.text == "ext_ready") {
                advance();
                expect(TokKind::LParen, "'('");
                const std::string pid = expect(TokKind::String, "providerId 字符串").text;
                expect(TokKind::RParen, "')'");
                auto n = std::make_shared<ExprNodeAst>();
                n->kind = "ext_ready";
                n->providerId = pid;
                return n;
            }
            if (t.text == "ext") return parseExtCall();

            if (ruleFormulas_.count(t.text) && peek(1).kind == TokKind::LParen) {
                const std::string fnName = advance().text;
                expect(TokKind::LParen, "'('");
                const Token argTok = expect(TokKind::Ident, "公式实参 (item 或聚合元素变量)");
                expect(TokKind::RParen, "')'");
                int32_t slot = 0;
                if (argTok.text == "item") slot = 0;
                else if (!activeElemParam_.empty() && argTok.text == activeElemParam_) slot = 1;
                else error(argTok, "公式 '" + fnName + "' 的参数必须为 'item' 或当前聚合元素变量");
                auto n = std::make_shared<ExprNodeAst>();
                n->kind = "formula_call";
                n->fnName = fnName;
                n->ctxSlot = slot;
                return n;
            }

            int32_t enumCanonicalId = 0;
            if (resolveExprEnumKeyword(t.text, enumCanonicalId)) {
                advance();
                auto n = std::make_shared<ExprNodeAst>();
                n->kind = "const_num";
                n->numVal = static_cast<double>(enumCanonicalId);
                return n;
            }
        }

        error(t, "非法的表达式起始符号 '" + t.text + "'");
        advance();
        auto f = std::make_shared<ExprNodeAst>();
        f->kind = "const_bool";
        f->boolVal = false;
        return f;
    }

    std::shared_ptr<ExprNodeAst> parseExtCall() {
        advance();  // 'ext'
        expect(TokKind::Dot, "'.'");
        const std::string pid = expect(TokKind::Ident, "外部提供者 ID").text;
        expect(TokKind::Dot, "'.'");
        const std::string fn = expect(TokKind::Ident, "外部函数名").text;
        expect(TokKind::LParen, "'('");
        std::vector<std::shared_ptr<ExprNodeAst>> args;
        if (peek().kind != TokKind::RParen) {
            while (true) {
                args.push_back(parseExpr());
                if (!match(TokKind::Comma)) break;
                if (peek().kind == TokKind::RParen) break;
            }
        }
        expect(TokKind::RParen, "')'");
        auto n = std::make_shared<ExprNodeAst>();
        n->kind = "ext_call";
        n->providerId = pid;
        n->fnName = fn;
        n->args = std::move(args);
        return n;
    }

    std::shared_ptr<ExprNodeAst> parseAggregateCall() {
        const Token aggTok = advance();
        if (insideLambda_) {
            error(aggTok, "禁止在聚合或 let 公式内嵌套调用 '" + aggTok.text + "'");
        }
        const char* aggOp = "all";
        if (aggTok.text == "any_of") aggOp = "any";
        else if (aggTok.text == "count_of") aggOp = "count";
        else if (aggTok.text == "sum_of") aggOp = "sum";
        else if (aggTok.text == "max_of") aggOp = "max";
        else if (aggTok.text == "min_of") aggOp = "min";

        expect(TokKind::LParen, "'('");
        if (peek().kind != TokKind::Ident || peek().text != "ext") {
            error(peek(), aggTok.text + " 第 1 个参数必须是外部集合调用（如 ext.stash.same_base(0, 0)）");
            auto f = std::make_shared<ExprNodeAst>();
            f->kind = "const_bool";
            f->boolVal = false;
            return f;
        }
        auto colCall = parseExtCall();
        expect(TokKind::Comma, "','");

        std::string lamParam = "x";
        std::shared_ptr<ExprNodeAst> lamBody;
        if (peek().kind == TokKind::Ident && ruleFormulas_.count(peek().text) && peek(1).kind != TokKind::FatArrow) {
            const std::string fnName = advance().text;
            lamBody = std::make_shared<ExprNodeAst>();
            lamBody->kind = "formula_call";
            lamBody->fnName = fnName;
            lamBody->ctxSlot = 1;
        } else {
            const Token pTok = expect(TokKind::Ident, "Lambda 元素变量名（如 x）");
            lamParam = pTok.text;
            if (lamParam == "item") error(pTok, "Lambda 元素变量名不能为 'item'");
            expect(TokKind::FatArrow, "'=>'");

            const std::string prevParam = activeElemParam_;
            const bool prevLambda = insideLambda_;
            activeElemParam_ = lamParam;
            insideLambda_ = true;
            lamBody = parseExpr();
            activeElemParam_ = prevParam;
            insideLambda_ = prevLambda;
        }

        std::shared_ptr<ExprNodeAst> defaultExpr;
        if (match(TokKind::Comma)) {
            const Token defKey = expect(TokKind::Ident, "'default'");
            if (defKey.text != "default") {
                error(defKey, "聚合第 3 个参数仅支持 'default: <表达式>'，实际遇到 '" + defKey.text + "'");
            }
            expect(TokKind::Colon, "':'");
            defaultExpr = parseExpr();
        }
        expect(TokKind::RParen, "')'");

        auto n = std::make_shared<ExprNodeAst>();
        n->kind = "agg_ext";
        n->op = aggOp;
        n->providerId = colCall->providerId;
        n->fnName = colCall->fnName;
        n->args = std::move(colCall->args);
        n->paramName = lamParam;
        n->child = std::move(lamBody);
        n->right = std::move(defaultExpr);
        return n;
    }

    std::shared_ptr<ExprNodeAst> parseItemAccess(int32_t ctxSlot) {
        const Token startTok = advance();
        std::string key;
        if (match(TokKind::LBracket)) {
            key = expect(TokKind::String, "属性键字符串").text;
            expect(TokKind::RBracket, "']'");
        } else if (match(TokKind::Dot)) {
            key = expect(TokKind::Ident, "属性名").text;
            while (match(TokKind::Dot)) {
                key.push_back('.');
                key += expect(TokKind::Ident, "子属性名").text;
            }
        } else {
            error(startTok, startTok.text + " 后必须跟 .<key> 或 [\"<key>\"]");
            auto f = std::make_shared<ExprNodeAst>();
            f->kind = "const_bool";
            f->boolVal = false;
            return f;
        }

        ExprNodeAst resolved;
        std::string vt;
        if (tryResolveItemPropKey(key, resolved, vt)) {
            resolved.ctxSlot = ctxSlot;
            return std::make_shared<ExprNodeAst>(std::move(resolved));
        }

        const std::string sug = suggestSimilarItemPropKey(key);
        const std::string hint = sug.empty() ? "" : ("（你是不是想写 " + startTok.text + "." + sug + "？）");
        error(startTok, "未知的 item 虚拟属性键 '" + key + "'" + hint);
        auto f = std::make_shared<ExprNodeAst>();
        f->kind = "const_bool";
        f->boolVal = false;
        return f;
    }
};

}  // namespace

std::string formatProfileGdsf(const FilterProfileAst& profile, const CatalogExpandMap* catalog) {
    std::vector<const FilterRuleAst*> precision;
    std::vector<const FilterRuleAst*> general;
    for (const auto& r : profile.rules) {
        if (r.isPrecision()) precision.push_back(&r);
        else general.push_back(&r);
    }
    std::stable_sort(precision.begin(), precision.end(), [](const FilterRuleAst* a, const FilterRuleAst* b) {
        return normalizeRecordPath(trimAsciiStr(a->targetBaseRecord)) <
               normalizeRecordPath(trimAsciiStr(b->targetBaseRecord));
    });

    std::string sb;
    sb.reserve(1024);
    const std::string profName = trimAsciiStr(profile.name).empty() ? "default" : profile.name;
    sb += "profile " + quoteGdsf(profName) + " {\n";
    std::string fb = getSchemaEnumKeyword("visibility", profile.fallbackMode);
    if (fb.empty()) fb = "vanilla";
    sb += "  fallback: " + fb + "\n";
    if (!trimAsciiStr(profile.description).empty()) {
        sb += "  desc: " + quoteGdsf(profile.description) + "\n";
    }
    sb += "}\n";

    for (const auto* r : precision) {
        sb.push_back('\n');
        appendRule(sb, *r, catalog);
    }
    for (const auto* r : general) {
        sb.push_back('\n');
        appendRule(sb, *r, catalog);
    }
    return sb;
}

std::string formatRuleGdsf(const FilterRuleAst& rule, const CatalogExpandMap* catalog) {
    std::string sb;
    sb.reserve(256);
    appendRule(sb, rule, catalog);
    while (!sb.empty() && sb.back() == '\n') sb.pop_back();
    return sb;
}

GdsfParseProfileResult parseProfileGdsf(
    const std::string& source, const CatalogExpandMap* catalog, const std::string& defaultId) {
    GdsfParseProfileResult res;
    GdsfParser parser(preprocessInput(source), catalog, res.errors);
    auto profile = parser.parseProfileFile(defaultId);
    if (!res.errors.empty()) return res;

    for (const auto& r : profile.rules) {
        checkRuleTypes(r, nullptr, [&](const std::string& msg) {
            res.errors.push_back("[规则「" + r.name + "」类型错误] " + msg);
        });
    }
    if (!res.errors.empty()) return res;

    profile.sortPrecisionRulesCanonical();
    res.value = std::move(profile);
    res.success = true;
    return res;
}

GdsfParseRulesResult parseRulesGdsf(const std::string& source, const CatalogExpandMap* catalog) {
    GdsfParseRulesResult res;
    GdsfParser parser(preprocessInput(source), catalog, res.errors);
    auto rules = parser.parseRuleList();
    if (!res.errors.empty()) return res;

    for (const auto& r : rules) {
        checkRuleTypes(r, nullptr, [&](const std::string& msg) {
            res.errors.push_back("[规则「" + r.name + "」类型错误] " + msg);
        });
    }
    if (!res.errors.empty()) return res;

    res.value = std::move(rules);
    res.success = true;
    return res;
}

}  // namespace vm
}  // namespace gdsf
