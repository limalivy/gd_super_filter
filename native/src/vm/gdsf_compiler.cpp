#include "vm/gdsf_compiler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <unordered_map>

#include "vm/gdsf_syntax.h"
#include "vm/gdsf_typechecker.h"
#include "vm/mini_json.h"
#include "vm/sfbin_format.h"
#include "vm/verifier.h"

namespace gdsf {
namespace vm {
namespace {

struct PrecisionEntry {
    uint64_t baseRecordHash = 0;
    std::string baseRecordNorm;
    uint32_t baseStrOff = 0;
    uint32_t entryPc = 0;
    uint16_t ruleIdx = 0;
};

struct PendingLambda {
    uint16_t lambdaId = 0;
    std::shared_ptr<ExprNodeAst> body;
    std::unordered_map<std::string, FormulaDefAst> formulas;
    int32_t ruleIdx = -1;
    std::string ruleName;
    uint32_t startPc = 0;
    uint32_t endPc = 0;
};

struct ExtImportEntry {
    uint32_t providerOff = 0;
    uint32_t fnOff = 0;
    uint8_t returnType = 0;
    uint8_t argc = 0;
    uint8_t argTypes[kMaxExtArgs] = {};
};

struct RecordSetEntry {
    std::vector<uint64_t> hashes;
    std::vector<uint32_t> strOffsets;
};

void pushU16LE(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void pushU32LE(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void pushU64LE(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

void pushF64LE(std::vector<uint8_t>& buf, double d) {
    uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof(bits));
    pushU64LE(buf, bits);
}

std::string inferExprTypeName(const ExprNodeAst* node) {
    if (!node) return "bool";
    const std::string& k = node->kind;
    if (k == "const_bool" || k == "has_flag" || k == "record_in" ||
        k == "cmp" || k == "and" || k == "or" || k == "not" || k == "ext_ready") {
        return "bool";
    }
    if (k == "agg_ext") {
        const std::string op = toLowerAsciiStr(node->op);
        return (op == "all" || op == "any") ? "bool" : "number";
    }
    if (k == "skill_augment") {
        return node->augmentMode == 3 ? "bool" : "number";
    }
    if (k == "const_str") return "string";
    return "number";
}

class CompilerImpl {
public:
    CompilerImpl(const ProviderMap& providers, const CatalogExpandMap* catalog, GdsfCompileOutput& out)
        : providers_(providers), catalog_(catalog), out_(out) {}

    void compile(const FilterProfileAst& profile) {
        if (profile.fallbackMode < 0 || profile.fallbackMode > 2) {
            addErr(-1, "", "非法 fallbackMode: " + std::to_string(profile.fallbackMode));
            return;
        }

        // 静态约束 1：精准过滤器底材必须非空且全方案唯一
        std::unordered_map<std::string, int32_t> precisionTargets;
        for (size_t i = 0; i < profile.rules.size(); ++i) {
            const auto& r = profile.rules[i];
            if (!r.isPrecision()) continue;
            if (trimAsciiStr(r.targetBaseRecord).empty()) {
                addErr(static_cast<int32_t>(i), r.name, "精准过滤器必须指定一个装备底材");
                continue;
            }
            const std::string normBase = normalizeRecordPath(r.targetBaseRecord);
            auto it = precisionTargets.find(normBase);
            if (it != precisionTargets.end()) {
                const std::string disp = r.targetBaseName.empty() ? normBase : r.targetBaseName;
                addErr(static_cast<int32_t>(i), r.name,
                       "同一装备底材「" + disp + "」只允许建立一条精准过滤器（已与规则 #" +
                           std::to_string(it->second + 1) + " 重复）");
            } else {
                precisionTargets[normBase] = static_cast<int32_t>(i);
            }
        }

        // 静态约束 2：对全部启用规则执行严格静态类型检查
        for (size_t i = 0; i < profile.rules.size(); ++i) {
            const auto& r = profile.rules[i];
            if (!r.enabled) continue;
            checkRuleTypes(r, &providers_, [&](const std::string& msg) {
                addErr(static_cast<int32_t>(i), r.name, msg);
            });
        }
        if (!out_.errors.empty()) return;

        // 分类启用规则
        std::vector<int32_t> precisionIndices;
        std::vector<int32_t> generalIndices;
        for (size_t i = 0; i < profile.rules.size(); ++i) {
            if (!profile.rules[i].enabled) continue;
            if (profile.rules[i].isPrecision()) precisionIndices.push_back(static_cast<int32_t>(i));
            else generalIndices.push_back(static_cast<int32_t>(i));
        }

        std::sort(precisionIndices.begin(), precisionIndices.end(), [&](int32_t a, int32_t b) {
            return normalizeRecordPath(profile.rules[static_cast<size_t>(a)].targetBaseRecord) <
                   normalizeRecordPath(profile.rules[static_cast<size_t>(b)].targetBaseRecord);
        });

        auto buildFormulaMap = [](const FilterRuleAst& r) {
            std::unordered_map<std::string, FormulaDefAst> m;
            for (const auto& f : r.formulas) {
                if (!trimAsciiStr(f.name).empty()) m[f.name] = f;
            }
            return m;
        };

        std::vector<PrecisionEntry> precisionTable;
        precisionTable.reserve(precisionIndices.size());
        int32_t enabledRules = 0, precisionCount = 0, generalCount = 0;

        // 阶段 1：编译全部启用的【精准过滤器】
        for (int32_t idx : precisionIndices) {
            const auto& rule = profile.rules[static_cast<size_t>(idx)];
            if (trimAsciiStr(rule.targetBaseRecord).empty()) continue;
            const auto stmts = rule.getEffectiveStatements();
            curStack_ = 0;
            const auto fMap = buildFormulaMap(rule);
            const std::string normBase = normalizeRecordPath(rule.targetBaseRecord);
            const uint32_t entryPc = static_cast<uint32_t>(code_.size());

            const bool alwaysHalts = emitStatements(stmts, idx, rule.name, false, &fMap);
            if (!alwaysHalts || code_.size() == entryPc) {
                emitOp(Opcode::END_PRECISION);
            }

            PrecisionEntry pe;
            pe.baseRecordHash = fnv1a64(normBase);
            pe.baseRecordNorm = normBase;
            pe.baseStrOff = internString(normBase);
            pe.entryPc = entryPc;
            pe.ruleIdx = static_cast<uint16_t>(idx);
            precisionTable.push_back(std::move(pe));
            ++precisionCount;
            ++enabledRules;
        }

        // 阶段 2：编译全部启用的【通用过滤器】
        uint32_t generalEntryPc = static_cast<uint32_t>(code_.size());
        for (int32_t idx : generalIndices) {
            const auto& rule = profile.rules[static_cast<size_t>(idx)];
            const auto stmts = rule.getEffectiveStatements();
            curStack_ = 0;
            const auto fMap = buildFormulaMap(rule);
            emitStatements(stmts, idx, rule.name, false, &fMap);
            ++generalCount;
            ++enabledRules;
        }
        uint32_t generalEndPc = static_cast<uint32_t>(code_.size());

        // 阶段 3：编译全部聚合 Lambda 无环子切片
        for (auto& lam : pendingLambdas_) {
            curStack_ = 0;
            curCtxSlot_ = 0;
            lam.startPc = static_cast<uint32_t>(code_.size());
            emitExpr(lam.body.get(), lam.ruleIdx, lam.ruleName, false, &lam.formulas, true, 1, nullptr);
            lam.endPc = static_cast<uint32_t>(code_.size());
        }

        if (!out_.errors.empty()) return;

        if (code_.empty()) {
            emitOp(Opcode::NOP);
            generalEntryPc = 0;
            generalEndPc = 1;
        }

        if (maxStack_ > kMaxStackDepth) {
            addErr(-1, "", "表达式栈深度 " + std::to_string(maxStack_) + " 超过 VM 安全上限 " + std::to_string(kMaxStackDepth));
            return;
        }
        if (code_.size() > kMaxBytecodeSize) {
            addErr(-1, "", "字节码长度 " + std::to_string(code_.size()) + " 超过上限 " + std::to_string(kMaxBytecodeSize));
            return;
        }

        std::sort(precisionTable.begin(), precisionTable.end(), [](const PrecisionEntry& a, const PrecisionEntry& b) {
            if (a.baseRecordHash != b.baseRecordHash) return a.baseRecordHash < b.baseRecordHash;
            return a.baseRecordNorm < b.baseRecordNorm;
        });

        // 序列化各段
        std::vector<uint8_t> rsBytes;
        if (!recordSets_.empty()) {
            pushU32LE(rsBytes, static_cast<uint32_t>(recordSets_.size()));
            for (const auto& rs : recordSets_) {
                pushU32LE(rsBytes, static_cast<uint32_t>(rs.hashes.size()));
                for (uint64_t h : rs.hashes) pushU64LE(rsBytes, h);
                for (uint32_t so : rs.strOffsets) pushU32LE(rsBytes, so);
            }
        }

        std::vector<uint8_t> extBytes;
        if (!extImports_.empty()) {
            pushU32LE(extBytes, static_cast<uint32_t>(extImports_.size()));
            for (const auto& e : extImports_) {
                pushU32LE(extBytes, e.providerOff);
                pushU32LE(extBytes, e.fnOff);
                extBytes.push_back(e.returnType);
                extBytes.push_back(e.argc);
                for (uint32_t i = 0; i < kMaxExtArgs; ++i) extBytes.push_back(e.argTypes[i]);
            }
        }

        std::vector<uint8_t> precBytes;
        if (!precisionTable.empty()) {
            pushU32LE(precBytes, static_cast<uint32_t>(precisionTable.size()));
            for (const auto& pe : precisionTable) {
                pushU64LE(precBytes, pe.baseRecordHash);
                pushU32LE(precBytes, pe.baseStrOff);
                pushU32LE(precBytes, pe.entryPc);
                pushU16LE(precBytes, pe.ruleIdx);
                pushU16LE(precBytes, 0);
            }
        }

        std::vector<uint8_t> lamBytes;
        if (!pendingLambdas_.empty()) {
            pushU32LE(lamBytes, static_cast<uint32_t>(pendingLambdas_.size()));
            for (const auto& lam : pendingLambdas_) {
                pushU32LE(lamBytes, lam.startPc);
                pushU32LE(lamBytes, lam.endPc);
                lamBytes.push_back(0);
                lamBytes.push_back(0);
                lamBytes.push_back(0);
                lamBytes.push_back(0);
            }
        }

        uint32_t curOff = static_cast<uint32_t>(sizeof(SfbinHeader));
        const uint32_t strOff  = curOff; curOff += static_cast<uint32_t>(strPool_.size());
        const uint32_t rsOff   = curOff; curOff += static_cast<uint32_t>(rsBytes.size());
        const uint32_t extOff  = curOff; curOff += static_cast<uint32_t>(extBytes.size());
        const uint32_t precOff = curOff; curOff += static_cast<uint32_t>(precBytes.size());
        const uint32_t lamOff  = curOff; curOff += static_cast<uint32_t>(lamBytes.size());
        const uint32_t bcOff   = curOff; curOff += static_cast<uint32_t>(code_.size());

        std::vector<uint8_t> fileBytes(curOff, 0);
        if (!strPool_.empty())  std::memcpy(fileBytes.data() + strOff,  strPool_.data(),  strPool_.size());
        if (!rsBytes.empty())   std::memcpy(fileBytes.data() + rsOff,   rsBytes.data(),   rsBytes.size());
        if (!extBytes.empty())  std::memcpy(fileBytes.data() + extOff,  extBytes.data(),  extBytes.size());
        if (!precBytes.empty()) std::memcpy(fileBytes.data() + precOff, precBytes.data(), precBytes.size());
        if (!lamBytes.empty())  std::memcpy(fileBytes.data() + lamOff,  lamBytes.data(),  lamBytes.size());
        if (!code_.empty())     std::memcpy(fileBytes.data() + bcOff,   code_.data(),     code_.size());

        const uint32_t crc = computeCrc32(fileBytes.data() + sizeof(SfbinHeader), fileBytes.size() - sizeof(SfbinHeader));

        SfbinHeader hdr{};
        std::memcpy(hdr.magic, kSfbinMagic, 4);
        hdr.formatVersion      = kSfbinFormatVersion;
        hdr.vmSpecVersion      = kSfbinVmSpecVersion;
        hdr.flags              = 0;
        hdr.crc32              = crc;
        hdr.fallbackMode       = static_cast<uint8_t>(profile.fallbackMode);
        hdr.maxStackDepth      = static_cast<uint8_t>(std::max(maxStack_, 1));
        hdr.reserved           = 0;
        hdr.ruleCount          = static_cast<uint32_t>(enabledRules);
        hdr.requiredCapsMask   = 0;
        hdr.stringPoolOff      = strOff;
        hdr.stringPoolSize     = static_cast<uint32_t>(strPool_.size());
        hdr.recordSetOff       = rsOff;
        hdr.recordSetSize      = static_cast<uint32_t>(rsBytes.size());
        hdr.extImportOff       = extOff;
        hdr.extImportSize      = static_cast<uint32_t>(extBytes.size());
        hdr.bytecodeOff        = bcOff;
        hdr.bytecodeSize       = static_cast<uint32_t>(code_.size());
        hdr.precisionTableOff  = precOff;
        hdr.precisionTableSize = static_cast<uint32_t>(precBytes.size());
        hdr.generalEntryPc     = generalEntryPc;
        hdr.generalEndPc       = generalEndPc;
        hdr.lambdaTableOff     = lamOff;
        hdr.lambdaTableSize    = static_cast<uint32_t>(lamBytes.size());
        hdr.reserved3          = 0;
        hdr.reserved4          = 0;
        std::memcpy(fileBytes.data(), &hdr, sizeof(hdr));

        // 内部直接经由同源 Verifier 自检，保证输出 100% 合法
        const auto vr = verifyAndLoadSfbin(fileBytes.data(), fileBytes.size(), 1);
        if (!vr.ok) {
            addErr(-1, "", "内部 Verifier 自检失败: " + vr.error);
            return;
        }

        out_.success = true;
        out_.bytecode = std::move(fileBytes);
        out_.enabledRuleCount = enabledRules;
        out_.precisionRuleCount = precisionCount;
        out_.generalRuleCount = generalCount;
        out_.maxStackDepth = std::max(maxStack_, 1);
        out_.recordSetCount = static_cast<int32_t>(recordSets_.size());
        out_.extImportCount = static_cast<int32_t>(extImports_.size());
    }

private:
    const ProviderMap& providers_;
    const CatalogExpandMap* catalog_ = nullptr;
    GdsfCompileOutput& out_;

    std::vector<uint8_t> strPool_;
    std::unordered_map<std::string, uint32_t> strCache_;
    std::vector<RecordSetEntry> recordSets_;
    std::vector<ExtImportEntry> extImports_;
    std::unordered_map<std::string, uint16_t> extImportMap_;
    std::vector<PendingLambda> pendingLambdas_;
    std::vector<uint8_t> code_;

    int32_t curStack_ = 0;
    int32_t maxStack_ = 0;
    int32_t curCtxSlot_ = 0;

    void addErr(int32_t ruleIdx, const std::string& ruleName, const std::string& msg) {
        out_.errors.push_back(GdsfCompileDiagnostic{true, ruleIdx, ruleName, msg});
    }
    void addWarn(int32_t ruleIdx, const std::string& ruleName, const std::string& msg) {
        out_.warnings.push_back(GdsfCompileDiagnostic{false, ruleIdx, ruleName, msg});
    }

    void adjustStack(int32_t delta) {
        curStack_ += delta;
        if (curStack_ > maxStack_) maxStack_ = curStack_;
    }

    uint32_t internString(const std::string& s) {
        auto it = strCache_.find(s);
        if (it != strCache_.end()) return it->second;
        const uint32_t pos = static_cast<uint32_t>(strPool_.size());
        strPool_.insert(strPool_.end(), s.begin(), s.end());
        strPool_.push_back(0);
        strCache_[s] = pos;
        return pos;
    }

    void emitOp(Opcode op) { code_.push_back(static_cast<uint8_t>(op)); }
    void emitU8(uint8_t v) { code_.push_back(v); }
    void emitU16(uint16_t v) { pushU16LE(code_, v); }
    void emitU32(uint32_t v) { pushU32LE(code_, v); }
    void emitU64(uint64_t v) { pushU64LE(code_, v); }
    void emitF64(double v)   { pushF64LE(code_, v); }

    size_t emitJumpPlaceholder(Opcode jmpOp) {
        emitOp(jmpOp);
        const size_t patchPos = code_.size();
        emitU16(0);
        return patchPos;
    }

    void patchJumpHere(size_t patchPos, int32_t ruleIdx, const std::string& ruleName) {
        const int64_t rel = static_cast<int64_t>(code_.size()) - static_cast<int64_t>(patchPos + 2);
        if (rel <= 0 || rel > 0xFFFF) {
            addErr(ruleIdx, ruleName, "跳转距离非法: " + std::to_string(rel));
            return;
        }
        code_[patchPos]     = static_cast<uint8_t>(rel & 0xFF);
        code_[patchPos + 1] = static_cast<uint8_t>((rel >> 8) & 0xFF);
    }

    uint16_t addRecordSet(const std::vector<std::string>& rawRecords) {
        std::set<std::string> uniq;
        for (const auto& r : rawRecords) {
            const std::string tr = trimAsciiStr(r);
            if (!tr.empty()) uniq.insert(normalizeRecordPath(tr));
        }
        std::vector<std::pair<uint64_t, std::string>> pairs;
        pairs.reserve(uniq.size());
        for (const auto& norm : uniq) {
            pairs.emplace_back(fnv1a64(norm), norm);
        }
        std::sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            return a.second < b.second;
        });

        RecordSetEntry entry;
        entry.hashes.reserve(pairs.size());
        entry.strOffsets.reserve(pairs.size());
        for (const auto& p : pairs) {
            entry.hashes.push_back(p.first);
            entry.strOffsets.push_back(internString(p.second));
        }
        const uint16_t idx = static_cast<uint16_t>(recordSets_.size());
        recordSets_.push_back(std::move(entry));
        return idx;
    }

    uint16_t addExtImport(const std::string& providerId, const std::string& fnName,
                          uint8_t returnType, const uint8_t* argTypes, uint8_t argc) {
        std::string key = providerId + "|" + fnName + "|" + std::to_string(returnType) + "|" + std::to_string(argc) + "|";
        for (uint8_t i = 0; i < argc && i < kMaxExtArgs; ++i) {
            if (i > 0) key.push_back(',');
            key += std::to_string(argTypes[i]);
        }
        auto it = extImportMap_.find(key);
        if (it != extImportMap_.end()) return it->second;

        ExtImportEntry entry;
        entry.providerOff = internString(providerId);
        entry.fnOff = internString(fnName);
        entry.returnType = returnType;
        entry.argc = argc;
        for (uint8_t i = 0; i < argc && i < kMaxExtArgs; ++i) {
            entry.argTypes[i] = argTypes[i];
        }
        const uint16_t slot = static_cast<uint16_t>(extImports_.size());
        extImports_.push_back(entry);
        extImportMap_[key] = slot;
        return slot;
    }

    std::vector<std::string> resolveNodeRecords(const ExprNodeAst& node, const std::string& kindName) const {
        if (!node.records.empty()) return node.records;
        std::vector<std::string> expanded;
        std::set<std::string> seen;
        for (const auto& tok : node.refTokens) {
            const auto paths = (catalog_ && !catalog_->empty())
                                   ? catalog_->expandSemanticRef(kindName, tok)
                                   : std::vector<std::string>{CatalogExpandMap::expandShortDbrPath(tok, kindName)};
            for (const auto& p : paths) {
                if (!p.empty() && seen.insert(p).second) expanded.push_back(p);
            }
        }
        return expanded;
    }

    void emitExpr(
        const ExprNodeAst* node,
        int32_t ruleIdx,
        const std::string& ruleName,
        bool allowBaseRecordInExpr,
        const std::unordered_map<std::string, FormulaDefAst>* ruleFormulas,
        bool isLambda,
        int32_t paramBindSlot,
        std::unordered_set<std::string>* formulaStack) {
        if (!node) {
            emitOp(Opcode::PUSH_BOOL);
            emitU8(1);
            adjustStack(+1);
            return;
        }

        auto ensureCtx = [&](int32_t nodeCtxSlot) {
            if (!isLambda) return;
            const int32_t target = (nodeCtxSlot == 1) ? paramBindSlot : 0;
            if (target != curCtxSlot_) {
                emitOp(Opcode::SELECT_CTX);
                emitU8(static_cast<uint8_t>(target));
                curCtxSlot_ = target;
            }
        };

        const std::string& k = node->kind;
        if (k == "const_bool") {
            emitOp(Opcode::PUSH_BOOL);
            emitU8(node->boolVal ? 1 : 0);
            adjustStack(+1);
            return;
        }
        if (k == "const_num") {
            if (!std::isfinite(node->numVal)) {
                addErr(ruleIdx, ruleName, "数值常量不能为 NaN 或 Infinity");
                return;
            }
            emitOp(Opcode::PUSH_NUM);
            emitF64(node->numVal);
            adjustStack(+1);
            return;
        }
        if (k == "const_int") {
            emitOp(Opcode::PUSH_NUM);
            emitF64(static_cast<double>(node->intVal));
            adjustStack(+1);
            return;
        }
        if (k == "const_float") {
            if (!std::isfinite(node->floatVal)) {
                addErr(ruleIdx, ruleName, "浮点常量不能为 NaN 或 Infinity");
                return;
            }
            emitOp(Opcode::PUSH_NUM);
            emitF64(static_cast<double>(node->floatVal));
            adjustStack(+1);
            return;
        }
        if (k == "const_str") {
            emitOp(Opcode::PUSH_STR);
            emitU32(internString(node->strVal));
            adjustStack(+1);
            return;
        }
        if (k == "item_class")  { ensureCtx(node->ctxSlot); emitOp(Opcode::LOAD_CLASS); adjustStack(+1); return; }
        if (k == "drop_class")  { ensureCtx(node->ctxSlot); emitOp(Opcode::LOAD_DROP_CLASS); adjustStack(+1); return; }
        if (k == "item_type")   { ensureCtx(node->ctxSlot); emitOp(Opcode::LOAD_ITEM_TYPE); adjustStack(+1); return; }
        if (k == "weapon_type") { ensureCtx(node->ctxSlot); emitOp(Opcode::LOAD_WEAPON_TYPE); adjustStack(+1); return; }
        if (k == "item_level")  { ensureCtx(node->ctxSlot); emitOp(Opcode::LOAD_ITEM_LEVEL); adjustStack(+1); return; }
        if (k == "req_level")   { ensureCtx(node->ctxSlot); emitOp(Opcode::LOAD_REQ_LEVEL); adjustStack(+1); return; }

        if (k == "has_flag") {
            if (node->flagId < 0 || node->flagId >= 10) {
                addErr(ruleIdx, ruleName, "非法的装备标记 flagId=" + std::to_string(node->flagId));
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::HAS_FLAG);
            emitU8(static_cast<uint8_t>(node->flagId));
            adjustStack(+1);
            return;
        }
        if (k == "record_in") {
            if (node->recordKind < 0 || node->recordKind >= 5) {
                addErr(ruleIdx, ruleName, "非法的 recordKind=" + std::to_string(node->recordKind));
                return;
            }
            if (node->recordKind == 0 && !allowBaseRecordInExpr) {
                addErr(ruleIdx, ruleName, "装备底材指定只能在「精准过滤器」中创建，禁止在通用过滤器或分支条件中使用");
                return;
            }
            const char* kindName = (node->recordKind == 1) ? "prefix"
                                 : (node->recordKind == 2) ? "suffix"
                                 : (node->recordKind == 3) ? "set"
                                 : (node->recordKind == 4) ? "ascendant" : "base";
            const auto recList = resolveNodeRecords(*node, kindName);
            if (recList.empty()) {
                addWarn(ruleIdx, ruleName, "记录匹配列表为空，将恒为假");
                emitOp(Opcode::PUSH_BOOL);
                emitU8(0);
                adjustStack(+1);
                return;
            }
            ensureCtx(node->ctxSlot);
            const uint16_t setIdx = addRecordSet(recList);
            emitOp(Opcode::MATCH_RECORD_SET);
            emitU8(static_cast<uint8_t>(node->recordKind));
            emitU16(setIdx);
            adjustStack(+1);
            return;
        }
        if (k == "prop_hash") {
            const std::string key = trimAsciiStr(node->strVal);
            if (key.empty()) {
                addErr(ruleIdx, ruleName, "prop_hash 缺少属性键名");
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_PROP_HASH);
            emitU64(fnv1a64(key));
            adjustStack(+1);
            return;
        }
        if (k == "char_stat") {
            if (node->mode < 0 || node->mode > 2) {
                addErr(ruleIdx, ruleName, "非法 char_stat mode=" + std::to_string(node->mode));
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_CHAR_STAT);
            emitU8(static_cast<uint8_t>(node->attrType));
            emitU8(static_cast<uint8_t>(node->mode));
            adjustStack(+1);
            return;
        }
        if (k == "combat_stat") {
            if (node->domain < 0 || node->domain >= 13) {
                addErr(ruleIdx, ruleName, "非法 combat_stat domain=" + std::to_string(node->domain));
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_COMBAT_STAT);
            emitU8(static_cast<uint8_t>(node->domain));
            emitU8(static_cast<uint8_t>(node->combatType));
            emitU8(static_cast<uint8_t>(node->dmgType));
            adjustStack(+1);
            return;
        }
        if (k == "skill_stat") {
            if (node->skillType < 1 || node->skillType > 4) {
                addErr(ruleIdx, ruleName, "非法 skill_stat skillType=" + std::to_string(node->skillType) + "（合法范围 1..4）");
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_SKILL_STAT);
            emitU8(static_cast<uint8_t>(node->skillType));
            emitU8(node->isMod != 0 ? 1 : 0);
            adjustStack(+1);
            return;
        }
        if (k == "shield_stat") {
            if (node->field < 0 || node->field >= 4) {
                addErr(ruleIdx, ruleName, "非法 shield_stat field=" + std::to_string(node->field));
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_SHIELD_STAT);
            emitU8(static_cast<uint8_t>(node->field));
            adjustStack(+1);
            return;
        }
        if (k == "pet_char_stat") {
            if (node->mode < 0 || node->mode > 2) {
                addErr(ruleIdx, ruleName, "非法 pet_char_stat mode=" + std::to_string(node->mode));
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_PET_CHAR_STAT);
            emitU8(static_cast<uint8_t>(node->attrType));
            emitU8(static_cast<uint8_t>(node->mode));
            adjustStack(+1);
            return;
        }
        if (k == "pet_combat_stat") {
            if (node->domain < 0 || node->domain >= 13) {
                addErr(ruleIdx, ruleName, "非法 pet_combat_stat domain=" + std::to_string(node->domain));
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_PET_COMBAT_STAT);
            emitU8(static_cast<uint8_t>(node->domain));
            emitU8(static_cast<uint8_t>(node->combatType));
            emitU8(static_cast<uint8_t>(node->dmgType));
            adjustStack(+1);
            return;
        }
        if (k == "conversion") {
            if (node->scope < 0 || node->scope > 1) {
                addErr(ruleIdx, ruleName, "非法 conversion scope=" + std::to_string(node->scope));
                return;
            }
            ensureCtx(node->ctxSlot);
            emitOp(Opcode::LOAD_CONVERSION);
            emitU8(static_cast<uint8_t>(node->scope));
            emitU8(static_cast<uint8_t>(node->fromType));
            emitU8(static_cast<uint8_t>(node->toType));
            adjustStack(+1);
            return;
        }
        if (k == "skill_augment") {
            if (node->augmentMode < 0 || node->augmentMode > 3) {
                addErr(ruleIdx, ruleName, "非法 skill_augment augmentMode=" + std::to_string(node->augmentMode));
                return;
            }
            if (node->augmentMode == 0) {
                ensureCtx(node->ctxSlot);
                emitOp(Opcode::LOAD_SKILL_AUGMENT);
                emitU8(0);
                emitU16(0xFFFF);
                adjustStack(+1);
            } else {
                const auto augRecs = resolveNodeRecords(*node, node->augmentMode == 1 ? "mastery" : "skill");
                if (augRecs.empty()) {
                    addWarn(ruleIdx, ruleName, "技能/专精匹配列表为空，将返回 0");
                    if (node->augmentMode == 3) {
                        emitOp(Opcode::PUSH_BOOL);
                        emitU8(0);
                    } else {
                        emitOp(Opcode::PUSH_NUM);
                        emitF64(0.0);
                    }
                    adjustStack(+1);
                    return;
                }
                ensureCtx(node->ctxSlot);
                const uint16_t setIdx = addRecordSet(augRecs);
                emitOp(Opcode::LOAD_SKILL_AUGMENT);
                emitU8(static_cast<uint8_t>(node->augmentMode));
                emitU16(setIdx);
                adjustStack(+1);
            }
            return;
        }
        if (k == "formula_call") {
            if (!ruleFormulas || ruleFormulas->find(node->fnName) == ruleFormulas->end()) {
                addErr(ruleIdx, ruleName, "未定义的局部公式 '" + node->fnName + "'");
                return;
            }
            std::unordered_set<std::string> localStk;
            auto* stk = formulaStack ? formulaStack : &localStk;
            if (!stk->insert(node->fnName).second) {
                addErr(ruleIdx, ruleName, "局部公式 '" + node->fnName + "' 存在递归调用，已禁止");
                return;
            }
            const int32_t nextBind = (node->ctxSlot == 1) ? paramBindSlot : 0;
            emitExpr(ruleFormulas->at(node->fnName).body.get(), ruleIdx, ruleName,
                     allowBaseRecordInExpr, ruleFormulas, isLambda, nextBind, stk);
            stk->erase(node->fnName);
            return;
        }
        if (k == "neg") {
            emitExpr(node->child ? node->child.get() : node->left.get(),
                     ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            emitOp(Opcode::NEG_F);
            return;
        }
        if (k == "math") {
            emitExpr(node->left.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            emitExpr(node->right.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            const std::string op = toLowerAsciiStr(node->op.empty() ? "add" : node->op);
            if (op == "add" || op == "+") emitOp(Opcode::ADD_F);
            else if (op == "sub" || op == "-") emitOp(Opcode::SUB_F);
            else if (op == "mul" || op == "*") emitOp(Opcode::MUL_F);
            else if (op == "div" || op == "/") emitOp(Opcode::DIV_F);
            else if (op == "min") emitOp(Opcode::MIN_F);
            else if (op == "max") emitOp(Opcode::MAX_F);
            else {
                addErr(ruleIdx, ruleName, "未知算术运算符: " + node->op);
                return;
            }
            adjustStack(-1);
            return;
        }
        if (k == "cmp") {
            emitExpr(node->left.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            emitExpr(node->right.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            const std::string op = toLowerAsciiStr(node->op.empty() ? "eq" : node->op);
            if (op == "eq" || op == "==") emitOp(Opcode::CMP_EQ);
            else if (op == "ne" || op == "!=") emitOp(Opcode::CMP_NE);
            else if (op == "gt" || op == ">") emitOp(Opcode::CMP_GT);
            else if (op == "ge" || op == ">=") emitOp(Opcode::CMP_GE);
            else if (op == "lt" || op == "<") emitOp(Opcode::CMP_LT);
            else if (op == "le" || op == "<=") emitOp(Opcode::CMP_LE);
            else {
                addErr(ruleIdx, ruleName, "未知比较运算符: " + node->op);
                return;
            }
            adjustStack(-1);
            return;
        }
        if (k == "not") {
            emitExpr(node->child ? node->child.get() : node->left.get(),
                     ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            emitOp(Opcode::NOT);
            return;
        }
        if (k == "and" || k == "or") {
            const bool isAnd = (k == "and");
            std::vector<const ExprNodeAst*> items;
            if (!node->children.empty()) {
                for (const auto& c : node->children) items.push_back(c.get());
            } else {
                if (node->left) items.push_back(node->left.get());
                if (node->right) items.push_back(node->right.get());
            }
            if (items.empty()) {
                emitOp(Opcode::PUSH_BOOL);
                emitU8(isAnd ? 1 : 0);
                adjustStack(+1);
                return;
            }
            emitExpr(items[0], ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            if (items.size() == 1) return;

            std::vector<size_t> patches;
            patches.reserve(items.size() - 1);
            for (size_t i = 1; i < items.size(); ++i) {
                if (isAnd) {
                    patches.push_back(emitJumpPlaceholder(Opcode::JMP_IF_FALSE_PEEK));
                    emitOp(Opcode::POP);
                    adjustStack(-1);
                    curCtxSlot_ = -1;
                    emitExpr(items[i], ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
                } else {
                    patches.push_back(emitJumpPlaceholder(Opcode::JMP_IF_TRUE_PEEK));
                    curCtxSlot_ = -1;
                    emitExpr(items[i], ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
                    emitOp(Opcode::OR_MERGE);
                    adjustStack(-1);
                }
            }
            for (size_t p : patches) patchJumpHere(p, ruleIdx, ruleName);
            curCtxSlot_ = -1;
            return;
        }
        if (k == "agg_ext") {
            if (isLambda) {
                addErr(ruleIdx, ruleName, "禁止在聚合 Lambda 内嵌套集合聚合");
                return;
            }
            const std::string pid = trimAsciiStr(node->providerId);
            const std::string fn  = trimAsciiStr(node->fnName);
            if (pid.empty() || fn.empty()) {
                addErr(ruleIdx, ruleName, "agg_ext 缺少外部集合 providerId 或 fnName");
                return;
            }
            if (node->args.size() > kMaxExtArgs) {
                addErr(ruleIdx, ruleName, "集合调用 " + pid + "." + fn + " 参数数量超过上限 " + std::to_string(kMaxExtArgs));
                return;
            }
            const std::string opLower = toLowerAsciiStr(node->op.empty() ? "all" : node->op);
            uint8_t aggOp = 255;
            if (opLower == "all") aggOp = 0;
            else if (opLower == "any") aggOp = 1;
            else if (opLower == "count") aggOp = 2;
            else if (opLower == "sum") aggOp = 3;
            else if (opLower == "max") aggOp = 4;
            else if (opLower == "min") aggOp = 5;
            if (aggOp == 255) {
                addErr(ruleIdx, ruleName, "未知聚合操作: " + node->op);
                return;
            }

            uint8_t argTypes[kMaxExtArgs] = {};
            auto pit = providers_.find(toLowerAsciiStr(pid));
            if (pit != providers_.end()) {
                const ProviderFnSpecAst* spec = nullptr;
                for (const auto& f : pit->second.functions) {
                    if (f.name == fn) { spec = &f; break; }
                }
                if (!spec) {
                    addWarn(ruleIdx, ruleName, "提供者 '" + pid + "' 的清单中未声明集合函数 '" + fn + "'");
                    for (size_t i = 0; i < node->args.size(); ++i) {
                        argTypes[i] = mapTypeNameToAbiByte(inferExprTypeName(node->args[i].get()));
                    }
                } else {
                    if (mapTypeNameToAbiByte(spec->returnType) != 6) {
                        addErr(ruleIdx, ruleName, "外部函数 " + pid + "." + fn + " 返回类型不是 collection，不能用于聚合");
                        return;
                    }
                    if (spec->args.size() != node->args.size()) {
                        addErr(ruleIdx, ruleName, "外部集合函数 " + pid + "." + fn + " 期望 " +
                                   std::to_string(spec->args.size()) + " 个参数，实际传入 " + std::to_string(node->args.size()) + " 个");
                        return;
                    }
                    for (size_t i = 0; i < spec->args.size(); ++i) {
                        const uint8_t at = mapTypeNameToAbiByte(spec->args[i].type);
                        if (at > 5) {
                            addErr(ruleIdx, ruleName, "外部集合函数 " + pid + "." + fn + " 第 " + std::to_string(i + 1) + " 个参数类型不能为 collection");
                            return;
                        }
                        argTypes[i] = at;
                    }
                }
            } else {
                addWarn(ruleIdx, ruleName, "外部提供者 '" + pid + "' 未在本机安装，编译仍将继续；运行时若缺失则该聚合返回 Unknown 并保守降级");
                for (size_t i = 0; i < node->args.size(); ++i) {
                    argTypes[i] = mapTypeNameToAbiByte(inferExprTypeName(node->args[i].get()));
                }
            }

            for (const auto& a : node->args) {
                emitExpr(a.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, false, 0, formulaStack);
            }
            uint8_t hasDefault = 0;
            if (node->right) {
                hasDefault = 1;
                emitExpr(node->right.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, false, 0, formulaStack);
            }

            const uint16_t slot = addExtImport(pid, fn, 6, argTypes, static_cast<uint8_t>(node->args.size()));
            const uint16_t lambdaId = static_cast<uint16_t>(pendingLambdas_.size());
            PendingLambda lam;
            lam.lambdaId = lambdaId;
            if (node->child) {
                lam.body = node->child;
            } else {
                lam.body = std::make_shared<ExprNodeAst>();
                lam.body->kind = "const_bool";
                lam.body->boolVal = true;
            }
            if (ruleFormulas) lam.formulas = *ruleFormulas;
            lam.ruleIdx = ruleIdx;
            lam.ruleName = ruleName;
            pendingLambdas_.push_back(std::move(lam));

            emitOp(Opcode::AGG_EXT);
            emitU16(slot);
            emitU8(static_cast<uint8_t>(node->args.size()));
            emitU8(aggOp);
            emitU16(lambdaId);
            emitU8(hasDefault);
            adjustStack(-static_cast<int32_t>(node->args.size() + hasDefault) + 1);
            return;
        }
        if (k == "ext_ready") {
            const std::string pid = trimAsciiStr(node->providerId);
            if (pid.empty()) {
                addErr(ruleIdx, ruleName, "ext_ready 缺少 providerId");
                return;
            }
            if (providers_.find(toLowerAsciiStr(pid)) == providers_.end()) {
                addWarn(ruleIdx, ruleName, "外部提供者 '" + pid + "' 当前未在本机安装，游戏内将按未就绪(false)处理");
            }
            const uint16_t slot = addExtImport(pid, "__ready__", 1, nullptr, 0);
            emitOp(Opcode::EXT_IS_READY);
            emitU16(slot);
            adjustStack(+1);
            return;
        }
        if (k == "ext_call") {
            const std::string pid = trimAsciiStr(node->providerId);
            const std::string fn  = trimAsciiStr(node->fnName);
            if (pid.empty() || fn.empty()) {
                addErr(ruleIdx, ruleName, "ext_call 缺少 providerId 或 fnName");
                return;
            }
            if (node->args.size() > kMaxExtArgs) {
                addErr(ruleIdx, ruleName, "外部函数 " + pid + "." + fn + " 参数数量超过上限 " + std::to_string(kMaxExtArgs));
                return;
            }

            uint8_t retType = 5;
            uint8_t argTypes[kMaxExtArgs] = {};
            auto pit = providers_.find(toLowerAsciiStr(pid));
            if (pit != providers_.end()) {
                const ProviderFnSpecAst* spec = nullptr;
                for (const auto& f : pit->second.functions) {
                    if (f.name == fn) { spec = &f; break; }
                }
                if (!spec) {
                    addWarn(ruleIdx, ruleName, "提供者 '" + pid + "' 的清单中未声明函数 '" + fn + "'");
                    retType = mapTypeNameToAbiByte(node->returnType.empty() ? "number" : node->returnType);
                    for (size_t i = 0; i < node->args.size(); ++i) {
                        const std::string t = (i < node->argTypes.size()) ? node->argTypes[i] : inferExprTypeName(node->args[i].get());
                        argTypes[i] = mapTypeNameToAbiByte(t);
                    }
                } else {
                    if (spec->args.size() != node->args.size()) {
                        addErr(ruleIdx, ruleName, "外部函数 " + pid + "." + fn + " 期望 " +
                                   std::to_string(spec->args.size()) + " 个参数，实际传入 " + std::to_string(node->args.size()) + " 个");
                        return;
                    }
                    retType = mapTypeNameToAbiByte(spec->returnType);
                    if (retType == 6) {
                        addErr(ruleIdx, ruleName, "外部集合函数 " + pid + "." + fn + " 不能作为标量直接调用，请配合聚合函数使用");
                        return;
                    }
                    for (size_t i = 0; i < spec->args.size(); ++i) {
                        const uint8_t at = mapTypeNameToAbiByte(spec->args[i].type);
                        if (at > 5) {
                            addErr(ruleIdx, ruleName, "外部函数 " + pid + "." + fn + " 第 " + std::to_string(i + 1) + " 个参数类型不能为 collection");
                            return;
                        }
                        argTypes[i] = at;
                    }
                }
            } else {
                addWarn(ruleIdx, ruleName, "外部提供者 '" + pid + "' 未在本机安装，编译仍将继续；运行时若缺失则该调用返回 Unknown 并保守降级");
                retType = mapTypeNameToAbiByte(node->returnType.empty() ? "number" : node->returnType);
                if (retType == 6) {
                    addErr(ruleIdx, ruleName, "外部集合函数 " + pid + "." + fn + " 不能作为标量直接调用，请配合聚合函数使用");
                    return;
                }
                for (size_t i = 0; i < node->args.size(); ++i) {
                    const std::string t = (i < node->argTypes.size()) ? node->argTypes[i] : inferExprTypeName(node->args[i].get());
                    argTypes[i] = mapTypeNameToAbiByte(t);
                }
            }

            for (const auto& a : node->args) {
                emitExpr(a.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, isLambda, paramBindSlot, formulaStack);
            }
            const uint16_t slot = addExtImport(pid, fn, retType, argTypes, static_cast<uint8_t>(node->args.size()));
            emitOp(Opcode::CALL_EXT);
            emitU16(slot);
            emitU8(static_cast<uint8_t>(node->args.size()));
            adjustStack(-static_cast<int32_t>(node->args.size()) + 1);
            return;
        }

        addErr(ruleIdx, ruleName, "不支持的表达式节点类型: " + k);
    }

    bool emitStatements(
        const std::vector<StmtNodeAst>& stmts,
        int32_t ruleIdx,
        const std::string& ruleName,
        bool allowBaseRecordInExpr,
        const std::unordered_map<std::string, FormulaDefAst>* ruleFormulas) {
        if (stmts.empty()) return false;

        for (const auto& stmt : stmts) {
            if (stmt.kind == "result") {
                const RuleActionAst act = stmt.hasAction ? stmt.action : RuleActionAst{1, 0, 0, 0, 0};
                if (act.visibility < 0 || act.visibility > 2 ||
                    act.beam < 0 || act.beam >= 7 ||
                    act.minimap < 0 || act.minimap >= 6 ||
                    act.sound < 0 || act.sound >= 5) {
                    addErr(ruleIdx, ruleName, "规则动作枚举值超出合法范围");
                    return false;
                }
                emitOp(Opcode::SET_ACTION);
                emitU8(0);
                emitU8(static_cast<uint8_t>(act.visibility));
                if (act.beam != 0) {
                    emitOp(Opcode::SET_ACTION);
                    emitU8(1);
                    emitU8(static_cast<uint8_t>(act.beam));
                }
                if (act.minimap != 0) {
                    emitOp(Opcode::SET_ACTION);
                    emitU8(2);
                    emitU8(static_cast<uint8_t>(act.minimap));
                }
                if (act.sound != 0) {
                    emitOp(Opcode::SET_ACTION);
                    emitU8(3);
                    emitU8(static_cast<uint8_t>(act.sound));
                }
                if (act.color != 0) {
                    emitOp(Opcode::SET_ACTION);
                    emitU8(4);
                    emitU8(static_cast<uint8_t>(act.color));
                }
                if (stmt.stopOnMatch) {
                    emitOp(Opcode::HALT);
                    emitU16(static_cast<uint16_t>(ruleIdx));
                    return true;
                }
            } else if (stmt.kind == "if_chain") {
                const bool hasElse = !stmt.elseBody.empty();
                if (stmt.branches.empty()) {
                    if (hasElse && emitStatements(stmt.elseBody, ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas)) {
                        return true;
                    }
                    continue;
                }
                std::vector<size_t> endPatches;
                bool allBranchesHalt = hasElse;

                for (size_t bi = 0; bi < stmt.branches.size(); ++bi) {
                    const auto& br = stmt.branches[bi];
                    curStack_ = 0;
                    emitExpr(br.condition.get(), ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas, false, 0, nullptr);
                    const size_t skipBranchPatch = emitJumpPlaceholder(Opcode::JMP_IF_FALSE_POP);
                    adjustStack(-1);

                    const size_t bodyStart = code_.size();
                    const bool branchHalts = emitStatements(br.body, ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas);
                    if (!branchHalts) allBranchesHalt = false;

                    const bool hasFollowing = (bi + 1 < stmt.branches.size()) || hasElse;
                    if (!branchHalts && hasFollowing) {
                        endPatches.push_back(emitJumpPlaceholder(Opcode::JMP_FWD));
                    } else if (code_.size() == bodyStart) {
                        emitOp(Opcode::NOP);
                    }
                    patchJumpHere(skipBranchPatch, ruleIdx, ruleName);
                }

                if (hasElse) {
                    const size_t elseStart = code_.size();
                    const bool elseHalts = emitStatements(stmt.elseBody, ruleIdx, ruleName, allowBaseRecordInExpr, ruleFormulas);
                    if (!elseHalts) allBranchesHalt = false;
                    if (code_.size() == elseStart && !endPatches.empty()) {
                        emitOp(Opcode::NOP);
                    }
                }

                for (size_t p : endPatches) {
                    if (code_.size() == p + 2) emitOp(Opcode::NOP);
                    patchJumpHere(p, ruleIdx, ruleName);
                }
                if (allBranchesHalt) return true;
            } else {
                addErr(ruleIdx, ruleName, "不支持的语句节点类型: " + stmt.kind);
            }
        }
        return false;
    }
};

}  // namespace

GdsfCompileOutput compileProfileAst(
    const FilterProfileAst& profile,
    const ProviderMap* extraProviders,
    const CatalogExpandMap* catalog) {
    GdsfCompileOutput out;
    ProviderMap merged = buildDefaultStandardProviders();
    if (extraProviders) {
        for (const auto& kv : *extraProviders) {
            merged[kv.first] = kv.second;
        }
    }
    CompilerImpl impl(merged, catalog, out);
    impl.compile(profile);
    return out;
}

GdsfCompileOutput compileGdsfText(
    const std::string& gdsfText,
    const ProviderMap* extraProviders,
    const CatalogExpandMap* catalog,
    const std::string& defaultId) {
    auto parsed = parseProfileGdsf(gdsfText, catalog, defaultId);
    if (!parsed.success) {
        GdsfCompileOutput out;
        for (const auto& e : parsed.errors) {
            out.errors.push_back(GdsfCompileDiagnostic{true, -1, "", e});
        }
        return out;
    }
    return compileProfileAst(parsed.value, extraProviders, catalog);
}

std::string serializeCompileOutputJson(const GdsfCompileOutput& out) {
    auto appendDiagArr = [](const std::vector<GdsfCompileDiagnostic>& list, std::string& s) {
        s.push_back('[');
        for (size_t i = 0; i < list.size(); ++i) {
            if (i > 0) s.push_back(',');
            s += "{\"isError\":";
            s += (list[i].isError ? "true" : "false");
            s += ",\"ruleIndex\":";
            s += std::to_string(list[i].ruleIndex);
            s += ",\"ruleName\":";
            appendJsonString(s, list[i].ruleName);
            s += ",\"message\":";
            appendJsonString(s, list[i].message);
            s.push_back('}');
        }
        s.push_back(']');
    };

    std::string s;
    s.reserve(256);
    s += "{\"success\":";
    s += (out.success ? "true" : "false");
    s += ",\"enabledRuleCount\":";
    s += std::to_string(out.enabledRuleCount);
    s += ",\"precisionRuleCount\":";
    s += std::to_string(out.precisionRuleCount);
    s += ",\"generalRuleCount\":";
    s += std::to_string(out.generalRuleCount);
    s += ",\"maxStackDepth\":";
    s += std::to_string(out.maxStackDepth);
    s += ",\"recordSetCount\":";
    s += std::to_string(out.recordSetCount);
    s += ",\"extImportCount\":";
    s += std::to_string(out.extImportCount);
    s += ",\"bytecodeSize\":";
    s += std::to_string(out.bytecode.size());
    s += ",\"errors\":";
    appendDiagArr(out.errors, s);
    s += ",\"warnings\":";
    appendDiagArr(out.warnings, s);
    s.push_back('}');
    return s;
}

}  // namespace vm
}  // namespace gdsf
