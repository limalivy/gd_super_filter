#include "vm/verifier.h"
#include "gdsf_ext_abi.h"

#include <algorithm>
#include <cstring>

namespace gdsf {
namespace vm {
namespace {

bool readU16(const uint8_t* p, size_t size, size_t& off, uint16_t& out) {
    if (off + 2 > size) return false;
    std::memcpy(&out, p + off, 2);
    off += 2;
    return true;
}

bool readU32(const uint8_t* p, size_t size, size_t& off, uint32_t& out) {
    if (off + 4 > size) return false;
    std::memcpy(&out, p + off, 4);
    off += 4;
    return true;
}

bool readU64(const uint8_t* p, size_t size, size_t& off, uint64_t& out) {
    if (off + 8 > size) return false;
    std::memcpy(&out, p + off, 8);
    off += 8;
    return true;
}

bool checkRange(uint32_t off, uint32_t sz, size_t total) {
    if (sz == 0) return off <= total;
    return static_cast<size_t>(off) <= total && static_cast<size_t>(sz) <= total - static_cast<size_t>(off);
}

bool isValidStrOffset(const std::vector<char>& pool, uint32_t off) {
    return off < pool.size();
}

VerifyResult fail(const std::string& msg) {
    VerifyResult r;
    r.ok = false;
    r.error = msg;
    return r;
}

struct SliceVerifyOpts {
    bool allowEndPrecision = false;
    bool allowElemCtx      = false;
    bool allowAgg          = true;
    bool allowAction       = true;
    bool requireExitDepth1 = false;
};

bool verifyBytecodeSlice(
    const uint8_t* code,
    const std::vector<uint8_t>& isInstStart,
    const std::vector<size_t>& allInstOffsets,
    size_t sliceStart,
    size_t sliceEnd,
    const SliceVerifyOpts& opts,
    int& maxObservedDepth,
    std::string& errOut) {
    if (sliceStart >= sliceEnd) {
        if (opts.requireExitDepth1) {
            errOut = "Lambda 子切片不能为空";
            return false;
        }
        return true;
    }
    if (!isInstStart[sliceStart]) {
        errOut = "分段入口未对齐指令边界";
        return false;
    }

    const size_t sliceLen = sliceEnd - sliceStart;
    std::vector<int> knownDepth(sliceLen, -1);
    knownDepth[0] = 0;
    bool sawExit = false;

    auto mergeDepth = [&](size_t target, int depth) -> bool {
        if (target == sliceEnd) {
            if (opts.requireExitDepth1 && depth != 1) return false;
            sawExit = true;
            return true;
        }
        if (target < sliceStart || target > sliceEnd || !isInstStart[target]) return false;
        if (depth < 0 || depth > kMaxStackDepth) return false;
        const size_t rel = target - sliceStart;
        if (knownDepth[rel] == -1) {
            knownDepth[rel] = depth;
            return true;
        }
        return knownDepth[rel] == depth;
    };

    auto it = std::lower_bound(allInstOffsets.begin(), allInstOffsets.end(), sliceStart);
    for (; it != allInstOffsets.end() && *it < sliceEnd; ++it) {
        const size_t cur = *it;
        const int sp = knownDepth[cur - sliceStart];
        if (sp < 0) continue;

        const Opcode op = static_cast<Opcode>(code[cur]);
        const int opBytes = opcodeOperandBytes(op);
        const size_t nextPc = cur + 1 + static_cast<size_t>(opBytes);
        if (nextPc > sliceEnd) {
            errOut = "指令跨越分段边界";
            return false;
        }
        const uint8_t* operands = code + cur + 1;

        int popCnt = 0;
        int pushCnt = 0;
        bool fallsThrough = true;
        bool hasJump = false;
        size_t jumpTarget = 0;
        int jumpDepth = 0;

        switch (op) {
            case Opcode::NOP:
                break;
            case Opcode::SELECT_CTX:
                if (operands[0] == 1 && !opts.allowElemCtx) {
                    errOut = "仅 Lambda 子切片内允许 SELECT_CTX(1)";
                    return false;
                }
                break;
            case Opcode::SET_ACTION:
                if (!opts.allowAction) {
                    errOut = "Lambda 子切片中禁止 SET_ACTION";
                    return false;
                }
                break;
            case Opcode::PUSH_BOOL:
            case Opcode::PUSH_I32:
            case Opcode::PUSH_F32:
            case Opcode::PUSH_NUM:
            case Opcode::PUSH_STR:
            case Opcode::LOAD_CLASS:
            case Opcode::LOAD_DROP_CLASS:
            case Opcode::LOAD_ITEM_TYPE:
            case Opcode::LOAD_WEAPON_TYPE:
            case Opcode::LOAD_ITEM_LEVEL:
            case Opcode::LOAD_REQ_LEVEL:
            case Opcode::HAS_FLAG:
            case Opcode::MATCH_RECORD_SET:
            case Opcode::LOAD_CHAR_STAT:
            case Opcode::LOAD_COMBAT_STAT:
            case Opcode::LOAD_SKILL_STAT:
            case Opcode::LOAD_SHIELD_STAT:
            case Opcode::LOAD_PET_CHAR_STAT:
            case Opcode::LOAD_PET_COMBAT_STAT:
            case Opcode::LOAD_CONVERSION:
            case Opcode::LOAD_SKILL_AUGMENT:
            case Opcode::LOAD_PROP_HASH:
            case Opcode::EXT_IS_READY:
                pushCnt = 1;
                break;
            case Opcode::POP:
                popCnt = 1;
                break;
            case Opcode::NOT:
            case Opcode::NEG_F:
                popCnt = 1;
                pushCnt = 1;
                break;
            case Opcode::ADD_F:
            case Opcode::SUB_F:
            case Opcode::MUL_F:
            case Opcode::DIV_F:
            case Opcode::MIN_F:
            case Opcode::MAX_F:
            case Opcode::CMP_EQ:
            case Opcode::CMP_NE:
            case Opcode::CMP_GT:
            case Opcode::CMP_GE:
            case Opcode::CMP_LT:
            case Opcode::CMP_LE:
            case Opcode::OR_MERGE:
                popCnt = 2;
                pushCnt = 1;
                break;
            case Opcode::CALL_EXT:
                popCnt = operands[2];
                pushCnt = 1;
                break;
            case Opcode::AGG_EXT:
                if (!opts.allowAgg) {
                    errOut = "Lambda 子切片中禁止嵌套 AGG_EXT";
                    return false;
                }
                popCnt = static_cast<int>(operands[2]) + (operands[6] != 0 ? 1 : 0);
                pushCnt = 1;
                break;
            case Opcode::JMP_FWD: {
                uint16_t rel = 0;
                std::memcpy(&rel, operands, 2);
                if (rel == 0) {
                    errOut = "JMP_FWD 相对偏移必须 > 0";
                    return false;
                }
                hasJump = true;
                fallsThrough = false;
                jumpTarget = nextPc + rel;
                jumpDepth = sp;
                break;
            }
            case Opcode::JMP_IF_FALSE_PEEK:
            case Opcode::JMP_IF_TRUE_PEEK: {
                if (sp < 1) {
                    errOut = "条件跳转栈下溢";
                    return false;
                }
                uint16_t rel = 0;
                std::memcpy(&rel, operands, 2);
                if (rel == 0) {
                    errOut = "条件跳转相对偏移必须 > 0";
                    return false;
                }
                hasJump = true;
                jumpTarget = nextPc + rel;
                jumpDepth = sp;
                break;
            }
            case Opcode::JMP_IF_FALSE_POP: {
                if (sp < 1) {
                    errOut = "JMP_IF_FALSE_POP 栈下溢";
                    return false;
                }
                uint16_t rel = 0;
                std::memcpy(&rel, operands, 2);
                if (rel == 0) {
                    errOut = "JMP_IF_FALSE_POP 相对偏移必须 > 0";
                    return false;
                }
                popCnt = 1;
                hasJump = true;
                jumpTarget = nextPc + rel;
                jumpDepth = sp - 1;
                break;
            }
            case Opcode::HALT:
                if (!opts.allowAction) {
                    errOut = "Lambda 子切片中禁止 HALT";
                    return false;
                }
                fallsThrough = false;
                break;
            case Opcode::END_PRECISION:
                if (!opts.allowEndPrecision) {
                    errOut = "当前分段中禁止出现 END_PRECISION";
                    return false;
                }
                fallsThrough = false;
                break;
        }

        if (sp < popCnt) {
            errOut = "字节码栈下溢";
            return false;
        }
        const int nextSp = sp - popCnt + pushCnt;
        if (nextSp > kMaxStackDepth) {
            errOut = "字节码栈溢出（超过 64）";
            return false;
        }
        if (nextSp > maxObservedDepth) maxObservedDepth = nextSp;

        if (hasJump) {
            if (jumpTarget <= cur) {
                errOut = "禁止非前向跳转";
                return false;
            }
            if (!mergeDepth(jumpTarget, jumpDepth)) {
                errOut = "跳转目标越界、未对齐指令边界或栈深不一致";
                return false;
            }
        }
        if (fallsThrough) {
            if (nextPc < sliceEnd) {
                if (!mergeDepth(nextPc, nextSp)) {
                    errOut = "控制流汇合点栈深不一致";
                    return false;
                }
            } else {
                if (!mergeDepth(sliceEnd, nextSp)) {
                    errOut = "Lambda 子切片出口栈深必须为 1";
                    return false;
                }
            }
        }
    }

    if (opts.requireExitDepth1 && !sawExit) {
        errOut = "Lambda 子切片缺少合法返回值出口";
        return false;
    }

    return true;
}

}  // namespace

bool CompiledProgram::matchRecordSet(uint16_t setIdx, std::string_view normalizedPath, uint64_t hash) const {
    if (setIdx >= recordSets.size()) return false;
    const auto& rs = recordSets[setIdx];
    if (rs.hashes.empty()) return false;
    auto it = std::lower_bound(rs.hashes.begin(), rs.hashes.end(), hash);
    while (it != rs.hashes.end() && *it == hash) {
        const size_t idx = static_cast<size_t>(it - rs.hashes.begin());
        const char* candidate = getString(rs.strOffsets[idx]);
        if (normalizedPath == candidate) return true;
        ++it;
    }
    return false;
}

const PrecisionDispatchEntry* CompiledProgram::findPrecisionEntry(std::string_view normalizedBasePath) const {
    if (normalizedBasePath.empty() || precisionHashHead.empty()) return nullptr;
    const uint64_t h = fnv1a64(normalizedBasePath);
    auto it = precisionHashHead.find(h);
    if (it == precisionHashHead.end()) return nullptr;
    uint32_t idx = it->second;
    while (idx < precisionEntries.size()) {
        const auto& e = precisionEntries[idx];
        if (normalizedBasePath == getString(e.baseStrOff)) {
            return &e;
        }
        idx = e.nextSameHash;
    }
    return nullptr;
}

VerifyResult verifyAndLoadSfbin(const uint8_t* data, size_t size, uint64_t versionId) {
    if (!data || size < sizeof(SfbinHeader)) {
        return fail("文件过小，缺少 96 字节 SfbinHeader");
    }

    SfbinHeader hdr{};
    std::memcpy(&hdr, data, sizeof(SfbinHeader));

    if (std::memcmp(hdr.magic, kSfbinMagic, 4) != 0) {
        return fail("Magic 不匹配（期望 GDSF）");
    }
    if (hdr.formatVersion != kSfbinFormatVersion) {
        return fail("不支持的 formatVersion（期望 v3）");
    }
    if (hdr.vmSpecVersion != kSfbinVmSpecVersion) {
        return fail("不支持的 vmSpecVersion（期望 v3）");
    }
    if (hdr.maxStackDepth > kMaxStackDepth) {
        return fail("maxStackDepth 超过安全上限 64");
    }
    if (hdr.bytecodeSize == 0 || hdr.bytecodeSize > kMaxBytecodeSize) {
        return fail("bytecodeSize 非法或超过上限");
    }
    if (hdr.generalEntryPc > hdr.generalEndPc || hdr.generalEndPc > hdr.bytecodeSize) {
        return fail("generalEntryPc / generalEndPc 越界");
    }
    if (hdr.fallbackMode > static_cast<uint8_t>(VisibilityAction::HIDE)) {
        return fail("fallbackMode 非法");
    }

    const uint32_t actualCrc = computeCrc32(data + sizeof(SfbinHeader), size - sizeof(SfbinHeader));
    if (actualCrc != hdr.crc32) {
        return fail("CRC32 校验失败（文件可能损坏或写入未完成）");
    }

    if (!checkRange(hdr.stringPoolOff, hdr.stringPoolSize, size) ||
        !checkRange(hdr.recordSetOff, hdr.recordSetSize, size) ||
        !checkRange(hdr.extImportOff, hdr.extImportSize, size) ||
        !checkRange(hdr.precisionTableOff, hdr.precisionTableSize, size) ||
        !checkRange(hdr.lambdaTableOff, hdr.lambdaTableSize, size) ||
        !checkRange(hdr.bytecodeOff, hdr.bytecodeSize, size)) {
        return fail("段偏移/长度越界");
    }

    auto prog = std::make_shared<CompiledProgram>();
    prog->versionId = versionId;
    prog->fallbackMode = static_cast<VisibilityAction>(hdr.fallbackMode);
    prog->maxStackDepth = hdr.maxStackDepth;
    prog->ruleCount = hdr.ruleCount;
    prog->requiredCapsMask = hdr.requiredCapsMask;
    prog->generalEntryPc = hdr.generalEntryPc;
    prog->generalEndPc = hdr.generalEndPc;

    // 1. StringPool
    if (hdr.stringPoolSize > 0) {
        prog->stringPool.resize(hdr.stringPoolSize);
        std::memcpy(prog->stringPool.data(), data + hdr.stringPoolOff, hdr.stringPoolSize);
        if (prog->stringPool.back() != '\0') {
            return fail("StringPool 末尾未以 '\\0' 终止");
        }
    }

    // 2. RecordSetSection
    if (hdr.recordSetSize > 0) {
        const uint8_t* p = data + hdr.recordSetOff;
        size_t off = 0;
        uint32_t setCount = 0;
        if (!readU32(p, hdr.recordSetSize, off, setCount) || setCount > 65535u) {
            return fail("RecordSetSection 头非法");
        }
        prog->recordSets.resize(setCount);
        for (uint32_t i = 0; i < setCount; ++i) {
            uint32_t cnt = 0;
            if (!readU32(p, hdr.recordSetSize, off, cnt) || cnt > 65535u) {
                return fail("RecordSet 条目数非法");
            }
            auto& rs = prog->recordSets[i];
            rs.hashes.resize(cnt);
            rs.strOffsets.resize(cnt);
            for (uint32_t j = 0; j < cnt; ++j) {
                if (!readU64(p, hdr.recordSetSize, off, rs.hashes[j])) {
                    return fail("RecordSet 哈希段截断");
                }
                if (j > 0 && rs.hashes[j] < rs.hashes[j - 1]) {
                    return fail("RecordSet 哈希未按升序排列");
                }
            }
            for (uint32_t j = 0; j < cnt; ++j) {
                if (!readU32(p, hdr.recordSetSize, off, rs.strOffsets[j])) {
                    return fail("RecordSet 字符串偏移截断");
                }
                if (!isValidStrOffset(prog->stringPool, rs.strOffsets[j])) {
                    return fail("RecordSet 字符串偏移越界");
                }
            }
        }
        if (off != hdr.recordSetSize) {
            return fail("RecordSetSection 存在多余尾字节");
        }
    }

    // 3. ExtImportSection (支持 v1 标量 + v2 集合 returnType=6)
    if (hdr.extImportSize > 0) {
        const uint8_t* p = data + hdr.extImportOff;
        size_t off = 0;
        uint32_t impCount = 0;
        if (!readU32(p, hdr.extImportSize, off, impCount) || impCount > 4096u) {
            return fail("ExtImportSection 头非法");
        }
        prog->extImports.resize(impCount);
        for (uint32_t i = 0; i < impCount; ++i) {
            uint32_t provOff = 0, fnOff = 0;
            if (!readU32(p, hdr.extImportSize, off, provOff) ||
                !readU32(p, hdr.extImportSize, off, fnOff) ||
                off + 2 + kMaxExtArgs > hdr.extImportSize) {
                return fail("ExtImportSection 条目截断");
            }
            if (!isValidStrOffset(prog->stringPool, provOff) ||
                !isValidStrOffset(prog->stringPool, fnOff)) {
                return fail("ExtImportSection 字符串偏移越界");
            }
            auto& e = prog->extImports[i];
            e.providerId = prog->getString(provOff);
            e.fnName = prog->getString(fnOff);
            e.returnType = p[off++];
            e.argc = p[off++];
            if (e.argc > kMaxExtArgs || e.returnType > 6) {
                return fail("ExtImportSection 参数个数或返回类型非法");
            }
            for (uint32_t a = 0; a < kMaxExtArgs; ++a) {
                e.argTypes[a] = p[off++];
                if (a < e.argc && e.argTypes[a] > 5) {
                    return fail("ExtImportSection 参数类型非法");
                }
            }
            if (e.providerId.empty() || e.fnName.empty()) {
                return fail("ExtImportSection providerId 或 fnName 为空");
            }
        }
        if (off != hdr.extImportSize) {
            return fail("ExtImportSection 存在多余尾字节");
        }
    }

    // 4. PrecisionTableSection
    if (hdr.precisionTableSize > 0) {
        const uint8_t* p = data + hdr.precisionTableOff;
        size_t off = 0;
        uint32_t pCount = 0;
        if (!readU32(p, hdr.precisionTableSize, off, pCount) || pCount > 65535u) {
            return fail("PrecisionTableSection 头非法");
        }
        if (off + static_cast<size_t>(pCount) * sizeof(PrecisionTableDiskEntry) != hdr.precisionTableSize) {
            return fail("PrecisionTableSection 长度不匹配");
        }
        prog->precisionEntries.resize(pCount);
        prog->precisionHashHead.reserve(pCount * 2 + 1);
        for (uint32_t i = 0; i < pCount; ++i) {
            PrecisionDispatchEntry& e = prog->precisionEntries[i];
            uint16_t reserved = 0;
            if (!readU64(p, hdr.precisionTableSize, off, e.baseRecordHash) ||
                !readU32(p, hdr.precisionTableSize, off, e.baseStrOff) ||
                !readU32(p, hdr.precisionTableSize, off, e.entryPc) ||
                !readU16(p, hdr.precisionTableSize, off, e.ruleIdx) ||
                !readU16(p, hdr.precisionTableSize, off, reserved)) {
                return fail("PrecisionTableSection 条目截断");
            }
            if (i > 0 && e.baseRecordHash < prog->precisionEntries[i - 1].baseRecordHash) {
                return fail("PrecisionTable 哈希未按升序排列");
            }
            if (!isValidStrOffset(prog->stringPool, e.baseStrOff)) {
                return fail("PrecisionTable baseStrOff 越界");
            }
            const std::string_view baseStr = prog->getString(e.baseStrOff);
            if (baseStr.empty() || fnv1a64(baseStr) != e.baseRecordHash) {
                return fail("PrecisionTable 底材路径为空或哈希不一致");
            }
            if (e.entryPc >= hdr.generalEntryPc) {
                return fail("PrecisionTable entryPc 越界");
            }

            auto hit = prog->precisionHashHead.find(e.baseRecordHash);
            if (hit != prog->precisionHashHead.end()) {
                uint32_t curIdx = hit->second;
                while (curIdx < prog->precisionEntries.size()) {
                    if (baseStr == prog->getString(prog->precisionEntries[curIdx].baseStrOff)) {
                        return fail("PrecisionTable 存在重复的精准装备底材");
                    }
                    curIdx = prog->precisionEntries[curIdx].nextSameHash;
                }
                e.nextSameHash = hit->second;
                hit->second = i;
            } else {
                prog->precisionHashHead.emplace(e.baseRecordHash, i);
            }
        }
    }

    if (prog->precisionEntries.empty() && hdr.generalEntryPc != 0) {
        return fail("无精准规则时 generalEntryPc 必须为 0");
    }

    // 5. LambdaTableSection
    if (hdr.lambdaTableSize > 0) {
        const uint8_t* p = data + hdr.lambdaTableOff;
        size_t off = 0;
        uint32_t lCount = 0;
        if (!readU32(p, hdr.lambdaTableSize, off, lCount) || lCount > 4096u) {
            return fail("LambdaTableSection 头非法");
        }
        if (off + static_cast<size_t>(lCount) * sizeof(LambdaTableDiskEntry) != hdr.lambdaTableSize) {
            return fail("LambdaTableSection 长度不匹配");
        }
        prog->lambdas.resize(lCount);
        for (uint32_t i = 0; i < lCount; ++i) {
            LambdaTableDiskEntry d{};
            std::memcpy(&d, p + off, sizeof(LambdaTableDiskEntry));
            off += sizeof(LambdaTableDiskEntry);
            if (d.startPc < hdr.generalEndPc || d.endPc > hdr.bytecodeSize || d.startPc >= d.endPc) {
                return fail("LambdaTable 子切片边界越界");
            }
            prog->lambdas[i] = LambdaSliceEntry{d.startPc, d.endPc, d.returnKind};
        }
    }

    // 6. 拷贝并解码全部字节码指令（Pass 1）
    prog->bytecode.resize(hdr.bytecodeSize);
    std::memcpy(prog->bytecode.data(), data + hdr.bytecodeOff, hdr.bytecodeSize);

    const uint8_t* code = prog->bytecode.data();
    const size_t codeLen = prog->bytecode.size();

    std::vector<uint8_t> isInstStart(codeLen, 0);
    std::vector<size_t> instOffsets;
    instOffsets.reserve(codeLen / 2 + 1);

    size_t pc = 0;
    while (pc < codeLen) {
        isInstStart[pc] = 1;
        instOffsets.push_back(pc);
        const Opcode op = static_cast<Opcode>(code[pc]);
        const int opBytes = opcodeOperandBytes(op);
        if (opBytes < 0) {
            return fail("遇到非法 Opcode");
        }
        if (pc + 1 + static_cast<size_t>(opBytes) > codeLen) {
            return fail("指令操作数截断");
        }

        const uint8_t* operands = code + pc + 1;
        switch (op) {
            case Opcode::SELECT_CTX:
                if (operands[0] > 1) return fail("SELECT_CTX slot 仅支持 0 或 1");
                break;
            case Opcode::PUSH_STR: {
                uint32_t strOff = 0;
                std::memcpy(&strOff, operands, 4);
                if (!isValidStrOffset(prog->stringPool, strOff)) {
                    return fail("PUSH_STR 字符串偏移越界");
                }
                break;
            }
            case Opcode::HAS_FLAG:
                if (operands[0] >= static_cast<uint8_t>(ItemFlag::COUNT)) return fail("HAS_FLAG 标志越界");
                break;
            case Opcode::MATCH_RECORD_SET: {
                const uint8_t kind = operands[0];
                uint16_t setIdx = 0;
                std::memcpy(&setIdx, operands + 1, 2);
                if (kind >= static_cast<uint8_t>(RecordKind::COUNT) || setIdx >= prog->recordSets.size()) {
                    return fail("MATCH_RECORD_SET kind 或 setIdx 越界");
                }
                break;
            }
            case Opcode::LOAD_CHAR_STAT:
            case Opcode::LOAD_PET_CHAR_STAT:
                if (operands[1] > 2) return fail("LOAD_*CHAR_STAT mode 非法");
                break;
            case Opcode::LOAD_COMBAT_STAT:
            case Opcode::LOAD_PET_COMBAT_STAT:
                if (operands[0] >= static_cast<uint8_t>(CombatDomain::COUNT) || operands[2] > 2) {
                    return fail("LOAD_*COMBAT_STAT domain/dmgType 非法");
                }
                break;
            case Opcode::LOAD_SKILL_STAT:
                if (operands[0] == 0 || operands[0] > 4 || operands[1] > 1) return fail("LOAD_SKILL_STAT 参数非法");
                break;
            case Opcode::LOAD_SHIELD_STAT:
                if (operands[0] > 3) return fail("LOAD_SHIELD_STAT field 非法");
                break;
            case Opcode::LOAD_CONVERSION:
                if (operands[0] > 1) return fail("LOAD_CONVERSION scope 非法");
                break;
            case Opcode::LOAD_SKILL_AUGMENT: {
                const uint8_t mode = operands[0];
                uint16_t setIdx = 0;
                std::memcpy(&setIdx, operands + 1, 2);
                if (mode >= static_cast<uint8_t>(SkillAugmentMode::COUNT)) return fail("LOAD_SKILL_AUGMENT mode 非法");
                if (mode != static_cast<uint8_t>(SkillAugmentMode::ALL_SKILLS) && setIdx >= prog->recordSets.size()) {
                    return fail("LOAD_SKILL_AUGMENT setIdx 越界");
                }
                break;
            }
            case Opcode::EXT_IS_READY: {
                uint16_t slot = 0;
                std::memcpy(&slot, operands, 2);
                if (slot >= prog->extImports.size()) return fail("EXT_IS_READY importSlot 越界");
                break;
            }
            case Opcode::CALL_EXT: {
                uint16_t slot = 0;
                std::memcpy(&slot, operands, 2);
                const uint8_t argc = operands[2];
                if (slot >= prog->extImports.size()) return fail("CALL_EXT importSlot 越界");
                if (prog->extImports[slot].returnType == GDSF_VAL_COLLECTION) return fail("CALL_EXT 不能直接调用集合导入");
                if (argc != prog->extImports[slot].argc) return fail("CALL_EXT argc 与导入表声明不匹配");
                break;
            }
            case Opcode::AGG_EXT: {
                uint16_t slot = 0, lambdaId = 0;
                std::memcpy(&slot, operands, 2);
                const uint8_t argc = operands[2];
                const uint8_t aggOp = operands[3];
                std::memcpy(&lambdaId, operands + 4, 2);
                const uint8_t hasDefault = operands[6];
                if (slot >= prog->extImports.size()) return fail("AGG_EXT importSlot 越界");
                if (prog->extImports[slot].returnType != GDSF_VAL_COLLECTION) return fail("AGG_EXT 必须绑定集合导入");
                if (argc != prog->extImports[slot].argc) return fail("AGG_EXT argc 与集合声明不匹配");
                if (aggOp >= static_cast<uint8_t>(AggOp::COUNT_ENUM)) return fail("AGG_EXT aggOp 非法");
                if (lambdaId >= prog->lambdas.size()) return fail("AGG_EXT lambdaId 越界");
                if (hasDefault > 1) return fail("AGG_EXT hasDefault 非法");
                break;
            }
            case Opcode::SET_ACTION: {
                const uint8_t kind = operands[0];
                const uint8_t val = operands[1];
                if (kind >= static_cast<uint8_t>(ActionKind::COUNT)) return fail("SET_ACTION kind 非法");
                if (kind == static_cast<uint8_t>(ActionKind::VISIBILITY) && val > 2) return fail("SET_ACTION visibility 非法");
                if (kind == static_cast<uint8_t>(ActionKind::BEAM) && val >= static_cast<uint8_t>(BeamStyle::COUNT)) return fail("SET_ACTION beam 非法");
                if (kind == static_cast<uint8_t>(ActionKind::MINIMAP) && val >= static_cast<uint8_t>(MinimapStyle::COUNT)) return fail("SET_ACTION minimap 非法");
                if (kind == static_cast<uint8_t>(ActionKind::SOUND) && val >= static_cast<uint8_t>(SoundStyle::COUNT)) return fail("SET_ACTION sound 非法");
                break;
            }
            default:
                break;
        }
        pc += 1 + static_cast<size_t>(opBytes);
    }

    // 7. Pass 2：按段独立校验精准切片、通用段与 Lambda 无环子切片
    int maxObservedDepth = 0;
    std::string sliceErr;

    if (!prog->precisionEntries.empty()) {
        std::vector<size_t> order(prog->precisionEntries.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return prog->precisionEntries[a].entryPc < prog->precisionEntries[b].entryPc;
        });

        SliceVerifyOpts precOpts;
        precOpts.allowEndPrecision = true;
        precOpts.allowElemCtx = false;
        precOpts.allowAgg = true;
        precOpts.allowAction = true;

        for (size_t k = 0; k < order.size(); ++k) {
            auto& pe = prog->precisionEntries[order[k]];
            const uint32_t sStart = pe.entryPc;
            const uint32_t sEnd = (k + 1 < order.size())
                ? prog->precisionEntries[order[k + 1]].entryPc
                : hdr.generalEntryPc;
            if (sEnd <= sStart) return fail("PrecisionTable 存在重复或非法的 entryPc");
            pe.endPc = sEnd;
            if (!verifyBytecodeSlice(code, isInstStart, instOffsets, sStart, sEnd, precOpts, maxObservedDepth, sliceErr)) {
                return fail(sliceErr);
            }
        }
    }

    if (hdr.generalEntryPc < hdr.generalEndPc) {
        SliceVerifyOpts genOpts;
        genOpts.allowEndPrecision = false;
        genOpts.allowElemCtx = false;
        genOpts.allowAgg = true;
        genOpts.allowAction = true;
        if (!verifyBytecodeSlice(code, isInstStart, instOffsets, hdr.generalEntryPc, hdr.generalEndPc, genOpts, maxObservedDepth, sliceErr)) {
            return fail(sliceErr);
        }
    }

    if (!prog->lambdas.empty()) {
        SliceVerifyOpts lamOpts;
        lamOpts.allowEndPrecision = false;
        lamOpts.allowElemCtx = true;
        lamOpts.allowAgg = false;     // 严禁嵌套聚合
        lamOpts.allowAction = false;  // 严禁副作用动作
        lamOpts.requireExitDepth1 = true;
        for (const auto& lam : prog->lambdas) {
            if (!verifyBytecodeSlice(code, isInstStart, instOffsets, lam.startPc, lam.endPc, lamOpts, maxObservedDepth, sliceErr)) {
                return fail("Lambda 子切片校验失败: " + sliceErr);
            }
        }
    }

    prog->maxStackDepth = static_cast<uint8_t>(maxObservedDepth);

    VerifyResult okRes;
    okRes.ok = true;
    okRes.program = std::move(prog);
    return okRes;
}

}  // namespace vm
}  // namespace gdsf
