#include "vm/gdsf_ast.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>

#include "vm/runtime_schema.h"
#include "vm/sfbin_format.h"

namespace gdsf {
namespace vm {

std::string toLowerAsciiStr(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

std::string trimAsciiStr(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

uint8_t mapTypeNameToAbiByte(const std::string& typeName) {
    const std::string t = toLowerAsciiStr(trimAsciiStr(typeName));
    if (t == "bool") return 1;
    if (t == "int" || t == "int32" || t == "i32") return 2;
    if (t == "float" || t == "float32" || t == "f32") return 3;
    if (t == "string" || t == "str") return 4;
    if (t == "float64" || t == "double" || t == "f64" || t == "number") return 5;
    if (t == "collection") return 6;
    return 5;
}

bool FilterRuleAst::isPrecision() const {
    return toLowerAsciiStr(category) == "precision";
}

std::vector<StmtNodeAst> FilterRuleAst::getEffectiveStatements() const {
    if (hasExplicitStatements || !statements.empty()) {
        return statements;
    }
    if (!condition && !hasLegacyAction) {
        return {};
    }
    StmtNodeAst resStmt;
    resStmt.kind = "result";
    resStmt.action = hasLegacyAction ? action : RuleActionAst{1, 0, 0, 0, 0};
    resStmt.hasAction = true;
    resStmt.stopOnMatch = stopOnMatch;

    if (!condition || (condition->kind == "const_bool" && condition->boolVal)) {
        return {resStmt};
    }

    StmtNodeAst chain;
    chain.kind = "if_chain";
    IfBranchAst br;
    br.condition = condition;
    br.body.push_back(std::move(resStmt));
    chain.branches.push_back(std::move(br));
    return {chain};
}

void FilterProfileAst::sortPrecisionRulesCanonical() {
    std::vector<FilterRuleAst> precision;
    std::vector<FilterRuleAst> general;
    precision.reserve(rules.size());
    general.reserve(rules.size());
    for (auto& r : rules) {
        if (r.isPrecision()) precision.push_back(std::move(r));
        else general.push_back(std::move(r));
    }
    std::stable_sort(precision.begin(), precision.end(), [](const FilterRuleAst& a, const FilterRuleAst& b) {
        return normalizeRecordPath(trimAsciiStr(a.targetBaseRecord)) <
               normalizeRecordPath(trimAsciiStr(b.targetBaseRecord));
    });
    rules.clear();
    rules.reserve(precision.size() + general.size());
    for (auto& r : precision) rules.push_back(std::move(r));
    for (auto& r : general) rules.push_back(std::move(r));
}

// ---- CatalogExpandMap ----

std::string CatalogExpandMap::toShortDbrPath(const std::string& fullPath, const std::string& kind) {
    const std::string norm = normalizeRecordPath(trimAsciiStr(fullPath));
    if (norm.empty()) return {};
    const std::string prefix = (kind == "skill" || kind == "mastery") ? "records/skills/" : "records/items/";
    if (norm.size() > prefix.size() + 4 &&
        norm.compare(0, prefix.size(), prefix) == 0 &&
        norm.compare(norm.size() - 4, 4, ".dbr") == 0) {
        return norm.substr(prefix.size(), norm.size() - prefix.size() - 4);
    }
    return norm;
}

std::string CatalogExpandMap::expandShortDbrPath(const std::string& token, const std::string& kind) {
    const std::string norm = normalizeRecordPath(trimAsciiStr(token));
    if (norm.empty()) return {};
    if (norm.compare(0, 8, "records/") == 0 ||
        (norm.size() >= 4 && norm.compare(norm.size() - 4, 4, ".dbr") == 0)) {
        return norm;
    }
    const std::string prefix = (kind == "skill" || kind == "mastery") ? "records/skills/" : "records/items/";
    return prefix + norm + ".dbr";
}

std::vector<std::string> CatalogExpandMap::expandSemanticRef(const std::string& kind, const std::string& token) const {
    const std::string trimmed = trimAsciiStr(token);
    if (trimmed.empty()) return {};
    const std::string kLower = toLowerAsciiStr(kind);

    const std::string tagLookup = kLower + ":" + toLowerAsciiStr(trimmed);
    auto it = tagToPaths.find(tagLookup);
    if (it != tagToPaths.end() && !it->second.empty()) {
        return it->second;
    }

    const std::string fullPath = expandShortDbrPath(trimmed, kLower);
    if (kLower == "prefix" || kLower == "suffix" || kLower == "skill") {
        auto git = pathToGroup.find(kLower + ":" + fullPath);
        if (git != pathToGroup.end() && !git->second.empty()) {
            return git->second;
        }
    }
    return {fullPath};
}

std::vector<std::string> CatalogExpandMap::compactToSemanticRefs(
    const std::string& kind, const std::vector<std::string>& recordPaths) const {
    std::vector<std::string> result;
    std::set<std::string> seen;
    const std::string kLower = toLowerAsciiStr(kind);

    for (const auto& raw : recordPaths) {
        const std::string norm = normalizeRecordPath(trimAsciiStr(raw));
        if (norm.empty()) continue;

        std::string token;
        auto it = pathToTag.find(kLower + ":" + norm);
        if (it != pathToTag.end() && !it->second.empty()) {
            token = it->second;
        } else {
            token = toShortDbrPath(norm, kLower);
        }
        if (seen.insert(token).second) {
            result.push_back(token);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::string CatalogExpandMap::resolveDisplayName(const std::string& recordPath, bool includeLevel) const {
    const std::string norm = normalizeRecordPath(trimAsciiStr(recordPath));
    if (norm.empty()) return {};
    if (includeLevel) {
        auto it = pathToDisplayNameLevel.find(norm);
        if (it != pathToDisplayNameLevel.end() && !it->second.empty()) return it->second;
    }
    auto it = pathToDisplayName.find(norm);
    if (it != pathToDisplayName.end() && !it->second.empty()) return it->second;

    // 兜底提取文件名
    const size_t slash = norm.find_last_of('/');
    std::string fn = (slash == std::string::npos) ? norm : norm.substr(slash + 1);
    if (fn.size() > 4 && fn.compare(fn.size() - 4, 4, ".dbr") == 0) {
        fn.resize(fn.size() - 4);
    }
    return fn;
}

std::string CatalogExpandMap::resolveGroupLabel(const std::vector<std::string>& recordPaths) const {
    std::vector<std::string> names;
    std::set<std::string> seenLower;
    for (const auto& p : recordPaths) {
        if (trimAsciiStr(p).empty()) continue;
        std::string name = resolveDisplayName(p, false);
        if (seenLower.insert(toLowerAsciiStr(name)).second) {
            names.push_back(std::move(name));
        }
    }
    if (names.empty()) return "未选择";
    if (names.size() <= 3) {
        std::string out;
        for (size_t i = 0; i < names.size(); ++i) {
            if (i > 0) out += "、";
            out += names[i];
        }
        return out;
    }
    return names[0] + "、" + names[1] + "、" + names[2] + " 等" + std::to_string(names.size()) + "项";
}

CatalogExpandMap parseCatalogExpandMapJson(const char* jsonUtf8) {
    CatalogExpandMap map;
    if (!jsonUtf8 || jsonUtf8[0] == '\0') return map;
    JVal root;
    if (!parseMiniJson(jsonUtf8, root) || root.kind != JVal::Kind::Object) return map;

    if (const JVal* entries = root.getCi("entries"); entries && entries->kind == JVal::Kind::Array) {
        // 兼容直接传入完整 ItemCatalog JSON 或精简 entries 列表
        for (const auto& e : entries->arr) {
            if (e.kind != JVal::Kind::Object) continue;
            const std::string kind = toLowerAsciiStr(e.getCi("kind") ? e.getCi("kind")->asStr() : "base");
            const std::string tagKey = e.getCi("tagKey") ? trimAsciiStr(e.getCi("tagKey")->asStr()) : "";
            const std::string recPath = normalizeRecordPath(e.getCi("recordPath") ? e.getCi("recordPath")->asStr() : "");
            std::vector<std::string> paths;
            if (const JVal* rp = e.getCi("recordPaths"); rp && rp->kind == JVal::Kind::Array) {
                for (const auto& p : rp->arr) {
                    const std::string np = normalizeRecordPath(trimAsciiStr(p.asStr()));
                    if (!np.empty()) paths.push_back(np);
                }
            }
            if (paths.empty() && !recPath.empty()) paths.push_back(recPath);

            if (!tagKey.empty() && !paths.empty()) {
                map.tagToPaths[kind + ":" + toLowerAsciiStr(tagKey)] = paths;
            }
            std::string compactTok;
            if ((kind == "prefix" || kind == "suffix") && !tagKey.empty()) {
                compactTok = tagKey;
            } else if (kind == "skill" && !recPath.empty()) {
                compactTok = CatalogExpandMap::toShortDbrPath(recPath, kind);
            }

            std::string disp;
            if (const JVal* zh = e.getCi("nameZh"); zh && !zh->asStr().empty()) disp = zh->asStr();
            else if (const JVal* en = e.getCi("nameEn"); en && !en->asStr().empty()) disp = en->asStr();
            const int32_t ilvl = e.getCi("itemLevel") ? e.getCi("itemLevel")->asI32(0) : 0;
            std::string dispLvl = (kind == "base" && ilvl > 0 && !disp.empty())
                                      ? (disp + " (Lv" + std::to_string(ilvl) + ")")
                                      : disp;

            for (const auto& p : paths) {
                if (!compactTok.empty()) map.pathToTag[kind + ":" + p] = compactTok;
                if (kind == "prefix" || kind == "suffix" || kind == "skill") {
                    map.pathToGroup[kind + ":" + p] = paths;
                }
                if (!disp.empty()) {
                    map.pathToDisplayName[p] = disp;
                    map.pathToDisplayNameLevel[p] = dispLvl;
                }
            }
        }
        return map;
    }

    // 精简 catalog_expand_map.json 格式：
    // { "tagToPaths": { "prefix:tagxxx": [...] }, "pathToTag": { ... }, "pathToDisplayName": { ... } }
    if (const JVal* t2p = root.getCi("tagToPaths"); t2p && t2p->kind == JVal::Kind::Object) {
        for (const auto& kv : t2p->obj) {
            if (kv.second.kind != JVal::Kind::Array) continue;
            std::vector<std::string> paths;
            for (const auto& p : kv.second.arr) {
                const std::string np = normalizeRecordPath(trimAsciiStr(p.asStr()));
                if (!np.empty()) paths.push_back(np);
            }
            if (paths.empty()) continue;
            const std::string keyLower = toLowerAsciiStr(kv.first);
            map.tagToPaths[keyLower] = paths;
            const size_t colon = keyLower.find(':');
            if (colon != std::string::npos) {
                const std::string k = keyLower.substr(0, colon);
                if (k == "prefix" || k == "suffix" || k == "skill") {
                    for (const auto& p : paths) {
                        map.pathToGroup[k + ":" + p] = paths;
                    }
                }
            }
        }
    }
    if (const JVal* p2t = root.getCi("pathToTag"); p2t && p2t->kind == JVal::Kind::Object) {
        for (const auto& kv : p2t->obj) {
            map.pathToTag[toLowerAsciiStr(kv.first)] = kv.second.asStr();
        }
    }
    if (const JVal* p2n = root.getCi("pathToDisplayName"); p2n && p2n->kind == JVal::Kind::Object) {
        for (const auto& kv : p2n->obj) {
            map.pathToDisplayName[normalizeRecordPath(kv.first)] = kv.second.asStr();
        }
    }
    if (const JVal* p2nl = root.getCi("pathToDisplayNameLevel"); p2nl && p2nl->kind == JVal::Kind::Object) {
        for (const auto& kv : p2nl->obj) {
            map.pathToDisplayNameLevel[normalizeRecordPath(kv.first)] = kv.second.asStr();
        }
    }
    return map;
}

// ---- Provider 清单解析 ----

namespace {

void parseOneProviderObj(const JVal& obj, ProviderMap& outProviders) {
    if (obj.kind != JVal::Kind::Object) return;
    const JVal* pidV = obj.getCi("providerId");
    if (!pidV || trimAsciiStr(pidV->asStr()).empty()) return;

    ProviderManifestAst pm;
    pm.providerId = trimAsciiStr(pidV->asStr());
    if (const JVal* dn = obj.getCi("displayName")) pm.displayName = dn->asStr();
    if (const JVal* fns = obj.getCi("functions"); fns && fns->kind == JVal::Kind::Array) {
        for (const auto& fj : fns->arr) {
            if (fj.kind != JVal::Kind::Object) continue;
            const JVal* fnNameV = fj.getCi("name");
            if (!fnNameV || trimAsciiStr(fnNameV->asStr()).empty()) continue;
            ProviderFnSpecAst fn;
            fn.name = trimAsciiStr(fnNameV->asStr());
            fn.returnType = fj.getCi("returnType") ? fj.getCi("returnType")->asStr("int32") : "int32";
            if (const JVal* argsJ = fj.getCi("args"); argsJ && argsJ->kind == JVal::Kind::Array) {
                for (const auto& aj : argsJ->arr) {
                    if (aj.kind != JVal::Kind::Object) continue;
                    ProviderArgSpecAst a;
                    a.name = aj.getCi("name") ? aj.getCi("name")->asStr("arg") : "arg";
                    a.type = aj.getCi("type") ? aj.getCi("type")->asStr("int32") : "int32";
                    fn.args.push_back(std::move(a));
                }
            }
            if (fn.args.size() <= kMaxExtArgs) {
                pm.functions.push_back(std::move(fn));
            }
        }
    }
    outProviders[toLowerAsciiStr(pm.providerId)] = std::move(pm);
}

}  // namespace

ProviderMap buildDefaultStandardProviders() {
    ProviderMap map;
    JVal root;
    if (!parseMiniJson(getRuntimeSchemaJson(), root)) return map;
    const JVal* stdArr = root.get("standardProviders");
    if (!stdArr || stdArr->kind != JVal::Kind::Array) return map;
    for (const auto& item : stdArr->arr) {
        parseOneProviderObj(item, map);
    }
    return map;
}

void mergeProvidersFromJson(const char* jsonUtf8, ProviderMap& outProviders) {
    if (!jsonUtf8 || jsonUtf8[0] == '\0') return;
    JVal root;
    if (!parseMiniJson(jsonUtf8, root)) return;
    if (root.kind == JVal::Kind::Array) {
        for (const auto& item : root.arr) parseOneProviderObj(item, outProviders);
    } else if (root.kind == JVal::Kind::Object) {
        parseOneProviderObj(root, outProviders);
    }
}

// ---- AST JSON 反序列化 ----

static bool parseActionFromJson(const JVal& j, RuleActionAst& out) {
    if (j.kind != JVal::Kind::Object) return false;
    out = RuleActionAst{};
    if (auto* v = j.getCi("visibility")) out.visibility = v->asI32(1);
    if (auto* v = j.getCi("beam"))       out.beam = v->asI32(0);
    if (auto* v = j.getCi("minimap"))    out.minimap = v->asI32(0);
    if (auto* v = j.getCi("sound"))      out.sound = v->asI32(0);
    if (auto* v = j.getCi("color"))      out.color = v->asI32(0);
    return true;
}

bool parseExprFromJson(const JVal& j, ExprNodeAst& out) {
    if (j.kind != JVal::Kind::Object) return false;
    out = ExprNodeAst{};
    if (auto* v = j.getCi("kind"))        out.kind = v->asStr("const_bool");
    if (auto* v = j.getCi("boolVal"))     out.boolVal = v->asBool(false);
    if (auto* v = j.getCi("intVal"))      out.intVal = v->asI32(0);
    if (auto* v = j.getCi("floatVal"))    out.floatVal = static_cast<float>(v->asNum(0.0));
    if (auto* v = j.getCi("numVal"))      out.numVal = v->asNum(0.0);
    if (auto* v = j.getCi("strVal"); v && v->kind == JVal::Kind::String) {
        out.strVal = v->str;
        out.hasStrVal = true;
    }
    if (auto* v = j.getCi("ctxSlot"))     out.ctxSlot = v->asI32(0);
    if (auto* v = j.getCi("paramName"))   out.paramName = v->asStr();
    if (auto* v = j.getCi("op"))          out.op = v->asStr();

    if (auto* v = j.getCi("left"); v && v->kind == JVal::Kind::Object) {
        out.left = std::make_shared<ExprNodeAst>();
        parseExprFromJson(*v, *out.left);
    }
    if (auto* v = j.getCi("right"); v && v->kind == JVal::Kind::Object) {
        out.right = std::make_shared<ExprNodeAst>();
        parseExprFromJson(*v, *out.right);
    }
    if (auto* v = j.getCi("child"); v && v->kind == JVal::Kind::Object) {
        out.child = std::make_shared<ExprNodeAst>();
        parseExprFromJson(*v, *out.child);
    }
    if (auto* v = j.getCi("children"); v && v->kind == JVal::Kind::Array) {
        for (const auto& ch : v->arr) {
            if (ch.kind != JVal::Kind::Object) continue;
            auto ptr = std::make_shared<ExprNodeAst>();
            parseExprFromJson(ch, *ptr);
            out.children.push_back(std::move(ptr));
        }
    }

    if (auto* v = j.getCi("flagId"))      out.flagId = v->asI32(0);
    if (auto* v = j.getCi("recordKind"))  out.recordKind = v->asI32(0);
    if (auto* v = j.getCi("records"); v && v->kind == JVal::Kind::Array) {
        for (const auto& r : v->arr) out.records.push_back(r.asStr());
    }
    if (auto* v = j.getCi("refTokens"); v && v->kind == JVal::Kind::Array) {
        for (const auto& r : v->arr) out.refTokens.push_back(r.asStr());
    }
    if (auto* v = j.getCi("displayLabel")) out.displayLabel = v->asStr();

    if (auto* v = j.getCi("attrType"))    out.attrType = v->asI32(0);
    if (auto* v = j.getCi("mode"))        out.mode = v->asI32(0);
    if (auto* v = j.getCi("domain"))      out.domain = v->asI32(0);
    if (auto* v = j.getCi("combatType"))  out.combatType = v->asI32(0);
    if (auto* v = j.getCi("dmgType"))     out.dmgType = v->asI32(1);
    if (auto* v = j.getCi("skillType"))   out.skillType = v->asI32(0);
    if (auto* v = j.getCi("isMod"))       out.isMod = v->asI32(0);
    if (auto* v = j.getCi("field"))       out.field = v->asI32(0);

    if (auto* v = j.getCi("scope"))       out.scope = v->asI32(0);
    if (auto* v = j.getCi("fromType"))    out.fromType = v->asI32(0);
    if (auto* v = j.getCi("toType"))      out.toType = v->asI32(0);
    if (auto* v = j.getCi("augmentMode")) out.augmentMode = v->asI32(0);

    if (auto* v = j.getCi("providerId"))  out.providerId = v->asStr();
    if (auto* v = j.getCi("fnName"))      out.fnName = v->asStr();
    if (auto* v = j.getCi("returnType"))  out.returnType = v->asStr();
    if (auto* v = j.getCi("argTypes"); v && v->kind == JVal::Kind::Array) {
        for (const auto& at : v->arr) out.argTypes.push_back(at.asStr());
    }
    if (auto* v = j.getCi("args"); v && v->kind == JVal::Kind::Array) {
        for (const auto& a : v->arr) {
            if (a.kind != JVal::Kind::Object) continue;
            auto ptr = std::make_shared<ExprNodeAst>();
            parseExprFromJson(a, *ptr);
            out.args.push_back(std::move(ptr));
        }
    }
    return true;
}

bool parseStmtFromJson(const JVal& j, StmtNodeAst& out) {
    if (j.kind != JVal::Kind::Object) return false;
    out = StmtNodeAst{};
    if (auto* v = j.getCi("kind")) out.kind = v->asStr("result");
    if (auto* v = j.getCi("branches"); v && v->kind == JVal::Kind::Array) {
        for (const auto& bj : v->arr) {
            if (bj.kind != JVal::Kind::Object) continue;
            IfBranchAst br;
            if (auto* c = bj.getCi("condition"); c && c->kind == JVal::Kind::Object) {
                br.condition = std::make_shared<ExprNodeAst>();
                parseExprFromJson(*c, *br.condition);
            }
            if (auto* body = bj.getCi("body"); body && body->kind == JVal::Kind::Array) {
                for (const auto& sj : body->arr) {
                    StmtNodeAst s;
                    if (parseStmtFromJson(sj, s)) br.body.push_back(std::move(s));
                }
            }
            out.branches.push_back(std::move(br));
        }
    }
    if (auto* v = j.getCi("elseBody"); v && v->kind == JVal::Kind::Array) {
        out.hasElseBody = true;
        for (const auto& sj : v->arr) {
            StmtNodeAst s;
            if (parseStmtFromJson(sj, s)) out.elseBody.push_back(std::move(s));
        }
    }
    if (auto* v = j.getCi("action"); v && v->kind == JVal::Kind::Object) {
        out.hasAction = parseActionFromJson(*v, out.action);
    }
    if (auto* v = j.getCi("stopOnMatch")) out.stopOnMatch = v->asBool(true);
    return true;
}

bool parseRuleFromJson(const JVal& j, FilterRuleAst& out) {
    if (j.kind != JVal::Kind::Object) return false;
    out = FilterRuleAst{};
    if (auto* v = j.getCi("id"))               out.id = v->asStr();
    if (auto* v = j.getCi("name"))             out.name = v->asStr("新规则");
    if (auto* v = j.getCi("enabled"))          out.enabled = v->asBool(true);
    if (auto* v = j.getCi("author"))           out.author = v->asStr();
    if (auto* v = j.getCi("comment"))          out.comment = v->asStr();
    if (auto* v = j.getCi("category"))         out.category = v->asStr("general");
    if (auto* v = j.getCi("targetBaseRecord")) out.targetBaseRecord = v->asStr();
    if (auto* v = j.getCi("targetBaseName"))   out.targetBaseName = v->asStr();

    if (auto* v = j.getCi("formulas"); v && v->kind == JVal::Kind::Array) {
        for (const auto& fj : v->arr) {
            if (fj.kind != JVal::Kind::Object) continue;
            FormulaDefAst f;
            if (auto* n = fj.getCi("name"))  f.name = n->asStr();
            if (auto* p = fj.getCi("param")) f.param = p->asStr("e");
            if (auto* b = fj.getCi("body"); b && b->kind == JVal::Kind::Object) {
                f.body = std::make_shared<ExprNodeAst>();
                parseExprFromJson(*b, *f.body);
            }
            out.formulas.push_back(std::move(f));
        }
    }
    if (auto* v = j.getCi("statements"); v && v->kind == JVal::Kind::Array) {
        out.hasExplicitStatements = true;
        for (const auto& sj : v->arr) {
            StmtNodeAst s;
            if (parseStmtFromJson(sj, s)) out.statements.push_back(std::move(s));
        }
    }
    if (auto* v = j.getCi("stopOnMatch")) out.stopOnMatch = v->asBool(true);
    if (auto* v = j.getCi("condition"); v && v->kind == JVal::Kind::Object) {
        out.condition = std::make_shared<ExprNodeAst>();
        parseExprFromJson(*v, *out.condition);
    }
    if (auto* v = j.getCi("action"); v && v->kind == JVal::Kind::Object) {
        out.hasLegacyAction = parseActionFromJson(*v, out.action);
    }
    return true;
}

bool parseProfileFromJson(const JVal& j, FilterProfileAst& out) {
    if (j.kind != JVal::Kind::Object) return false;
    out = FilterProfileAst{};
    if (auto* v = j.getCi("schemaVersion")) out.schemaVersion = v->asI32(2);
    if (auto* v = j.getCi("id"))            out.id = v->asStr("default");
    if (auto* v = j.getCi("name"))          out.name = v->asStr("默认方案");
    if (auto* v = j.getCi("description"))   out.description = v->asStr();
    if (auto* v = j.getCi("fallbackMode"))  out.fallbackMode = v->asI32(0);
    if (auto* v = j.getCi("rules"); v && v->kind == JVal::Kind::Array) {
        for (const auto& rj : v->arr) {
            FilterRuleAst r;
            if (parseRuleFromJson(rj, r)) out.rules.push_back(std::move(r));
        }
    }
    return true;
}

// ---- AST JSON 序列化（与 C# RuleModels.cs / Blockly camelCase 100% 一致）----

static void serializeActionToJson(const RuleActionAst& a, std::string& out) {
    out += "{\"visibility\":";
    out += std::to_string(a.visibility);
    out += ",\"beam\":";
    out += std::to_string(a.beam);
    out += ",\"minimap\":";
    out += std::to_string(a.minimap);
    out += ",\"sound\":";
    out += std::to_string(a.sound);
    out += ",\"color\":";
    out += std::to_string(a.color);
    out.push_back('}');
}

static void serializeStringArray(const std::vector<std::string>& arr, std::string& out) {
    out.push_back('[');
    for (size_t i = 0; i < arr.size(); ++i) {
        if (i > 0) out.push_back(',');
        appendJsonString(out, arr[i]);
    }
    out.push_back(']');
}

void serializeExprToJson(const ExprNodeAst& n, std::string& out) {
    out += "{\"kind\":";
    appendJsonString(out, n.kind);

    if (n.boolVal) out += ",\"boolVal\":true";
    if (n.intVal != 0) { out += ",\"intVal\":"; out += std::to_string(n.intVal); }
    if (n.floatVal != 0.0f) { out += ",\"floatVal\":"; out += formatJsonDouble(n.floatVal); }
    if (n.numVal != 0.0 || n.kind == "const_num") { out += ",\"numVal\":"; out += formatJsonDouble(n.numVal); }
    if (n.hasStrVal || !n.strVal.empty()) { out += ",\"strVal\":"; appendJsonString(out, n.strVal); }
    if (n.ctxSlot != 0) { out += ",\"ctxSlot\":"; out += std::to_string(n.ctxSlot); }
    if (!n.paramName.empty()) { out += ",\"paramName\":"; appendJsonString(out, n.paramName); }

    if (!n.op.empty()) { out += ",\"op\":"; appendJsonString(out, n.op); }
    if (n.left) { out += ",\"left\":"; serializeExprToJson(*n.left, out); }
    if (n.right) { out += ",\"right\":"; serializeExprToJson(*n.right, out); }
    if (n.child) { out += ",\"child\":"; serializeExprToJson(*n.child, out); }
    if (!n.children.empty()) {
        out += ",\"children\":[";
        for (size_t i = 0; i < n.children.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (n.children[i]) serializeExprToJson(*n.children[i], out);
            else out += "null";
        }
        out.push_back(']');
    }

    if (n.flagId != 0 || n.kind == "has_flag") { out += ",\"flagId\":"; out += std::to_string(n.flagId); }
    if (n.recordKind != 0 || n.kind == "record_in") { out += ",\"recordKind\":"; out += std::to_string(n.recordKind); }
    if (!n.records.empty()) { out += ",\"records\":"; serializeStringArray(n.records, out); }
    if (!n.refTokens.empty()) { out += ",\"refTokens\":"; serializeStringArray(n.refTokens, out); }
    if (!n.displayLabel.empty()) { out += ",\"displayLabel\":"; appendJsonString(out, n.displayLabel); }

    if (n.attrType != 0) { out += ",\"attrType\":"; out += std::to_string(n.attrType); }
    if (n.mode != 0) { out += ",\"mode\":"; out += std::to_string(n.mode); }
    if (n.domain != 0) { out += ",\"domain\":"; out += std::to_string(n.domain); }
    if (n.combatType != 0) { out += ",\"combatType\":"; out += std::to_string(n.combatType); }
    if (n.dmgType != 1 || n.kind == "combat_stat" || n.kind == "pet_combat_stat") {
        out += ",\"dmgType\":"; out += std::to_string(n.dmgType);
    }
    if (n.skillType != 0) { out += ",\"skillType\":"; out += std::to_string(n.skillType); }
    if (n.isMod != 0) { out += ",\"isMod\":"; out += std::to_string(n.isMod); }
    if (n.field != 0) { out += ",\"field\":"; out += std::to_string(n.field); }

    if (n.scope != 0) { out += ",\"scope\":"; out += std::to_string(n.scope); }
    if (n.fromType != 0) { out += ",\"fromType\":"; out += std::to_string(n.fromType); }
    if (n.toType != 0) { out += ",\"toType\":"; out += std::to_string(n.toType); }
    if (n.augmentMode != 0 || n.kind == "skill_augment") {
        out += ",\"augmentMode\":"; out += std::to_string(n.augmentMode);
    }

    if (!n.providerId.empty()) { out += ",\"providerId\":"; appendJsonString(out, n.providerId); }
    if (!n.fnName.empty()) { out += ",\"fnName\":"; appendJsonString(out, n.fnName); }
    if (!n.returnType.empty()) { out += ",\"returnType\":"; appendJsonString(out, n.returnType); }
    if (!n.argTypes.empty()) { out += ",\"argTypes\":"; serializeStringArray(n.argTypes, out); }
    if (!n.args.empty()) {
        out += ",\"args\":[";
        for (size_t i = 0; i < n.args.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (n.args[i]) serializeExprToJson(*n.args[i], out);
            else out += "null";
        }
        out.push_back(']');
    }
    out.push_back('}');
}

void serializeStmtToJson(const StmtNodeAst& s, std::string& out) {
    out += "{\"kind\":";
    appendJsonString(out, s.kind);
    if (s.kind == "if_chain") {
        out += ",\"branches\":[";
        for (size_t i = 0; i < s.branches.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += "{\"condition\":";
            if (s.branches[i].condition) serializeExprToJson(*s.branches[i].condition, out);
            else out += "null";
            out += ",\"body\":[";
            for (size_t j = 0; j < s.branches[i].body.size(); ++j) {
                if (j > 0) out.push_back(',');
                serializeStmtToJson(s.branches[i].body[j], out);
            }
            out += "]}";
        }
        out.push_back(']');
        if (s.hasElseBody || !s.elseBody.empty()) {
            out += ",\"elseBody\":[";
            for (size_t i = 0; i < s.elseBody.size(); ++i) {
                if (i > 0) out.push_back(',');
                serializeStmtToJson(s.elseBody[i], out);
            }
            out.push_back(']');
        }
    } else {
        out += ",\"action\":";
        serializeActionToJson(s.action, out);
        out += ",\"stopOnMatch\":";
        out += (s.stopOnMatch ? "true" : "false");
    }
    out.push_back('}');
}

void serializeRuleToJson(const FilterRuleAst& r, std::string& out) {
    out += "{\"id\":";
    appendJsonString(out, r.id);
    out += ",\"name\":";
    appendJsonString(out, r.name);
    out += ",\"enabled\":";
    out += (r.enabled ? "true" : "false");
    out += ",\"author\":";
    appendJsonString(out, r.author);
    out += ",\"comment\":";
    appendJsonString(out, r.comment);
    out += ",\"category\":";
    appendJsonString(out, r.category);
    if (!r.targetBaseRecord.empty()) {
        out += ",\"targetBaseRecord\":";
        appendJsonString(out, r.targetBaseRecord);
    }
    if (!r.targetBaseName.empty()) {
        out += ",\"targetBaseName\":";
        appendJsonString(out, r.targetBaseName);
    }
    if (!r.formulas.empty()) {
        out += ",\"formulas\":[";
        for (size_t i = 0; i < r.formulas.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += "{\"name\":";
            appendJsonString(out, r.formulas[i].name);
            out += ",\"param\":";
            appendJsonString(out, r.formulas[i].param);
            out += ",\"body\":";
            if (r.formulas[i].body) serializeExprToJson(*r.formulas[i].body, out);
            else out += "{\"kind\":\"const_num\",\"numVal\":0}";
            out.push_back('}');
        }
        out.push_back(']');
    }
    out += ",\"statements\":[";
    const auto eff = r.getEffectiveStatements();
    for (size_t i = 0; i < eff.size(); ++i) {
        if (i > 0) out.push_back(',');
        serializeStmtToJson(eff[i], out);
    }
    out += "],\"stopOnMatch\":";
    out += (r.stopOnMatch ? "true" : "false");
    out.push_back('}');
}

void serializeProfileToJson(const FilterProfileAst& p, std::string& out) {
    out += "{\"schemaVersion\":";
    out += std::to_string(p.schemaVersion);
    out += ",\"id\":";
    appendJsonString(out, p.id);
    out += ",\"name\":";
    appendJsonString(out, p.name);
    out += ",\"description\":";
    appendJsonString(out, p.description);
    out += ",\"fallbackMode\":";
    out += std::to_string(p.fallbackMode);
    out += ",\"rules\":[";
    for (size_t i = 0; i < p.rules.size(); ++i) {
        if (i > 0) out.push_back(',');
        serializeRuleToJson(p.rules[i], out);
    }
    out += "]}";
}

}  // namespace vm
}  // namespace gdsf
