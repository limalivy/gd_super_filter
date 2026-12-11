#include "game/abi.h"
#include "game/game_enum_bridge.h"
#include "game/symbols.h"
#include "vm/sfbin_format.h"
#include "gdsf_ext_abi.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <string>

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT(cond, msg) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] %s (line %d)\n", msg, __LINE__); \
        ++g_fail; \
    } else { \
        ++g_pass; \
    } \
} while (0)

int main() {
    // 1. 符号表完整性：零硬编码 RVA，无重复导出，目标指针非空
    size_t count = 0;
    const gdsf::game::SymDef* syms = gdsf::game::symbolTable(&count);
    EXPECT(syms != nullptr && count >= 60, "symbolTable non-empty (>=60)");

    std::set<std::string> seen;
    int gameCount = 0;
    int engineCount = 0;
    for (size_t i = 0; i < count; ++i) {
        const auto& s = syms[i];
        EXPECT(s.rva == 0, "symbol rva must be 0");
        EXPECT(s.module != nullptr && s.mangled != nullptr && s.mangled[0] != '\0', "symbol module/mangled non-empty");
        EXPECT(s.target != nullptr, "symbol target non-null");
        std::string mod = s.module ? s.module : "";
        if (mod == "Game.dll") ++gameCount;
        else if (mod == "Engine.dll") ++engineCount;
        else EXPECT(false, "unknown module name");

        std::string key = mod + "|" + (s.mangled ? s.mangled : "");
        EXPECT(seen.insert(key).second, "duplicate symbol entry");
    }
    EXPECT(gameCount >= 45, "Game.dll symbol count >= 45");
    EXPECT(engineCount >= 12, "Engine.dll symbol count >= 12");

    // 2. ScopedMsvcString 短串与长串 ABI 兼容验证
    {
        gdsf::game::ScopedMsvcString shortStr("abc123");
        EXPECT(shortStr.ms.cap == 15, "short SSO cap == 15");
        EXPECT(shortStr.ms.size == 6, "short size == 6");
        EXPECT(shortStr.ms.toStdString() == "abc123", "short roundtrip");

        std::string longSrc = "records/items/gearhead/d001_head.dbr";
        gdsf::game::ScopedMsvcString longStr(longSrc);
        EXPECT(longStr.ms.cap >= 16, "long cap >= 16");
        EXPECT(longStr.ms.size == longSrc.size(), "long size matches");
        EXPECT(longStr.ms.toStdString() == longSrc, "long roundtrip");
    }

    // 3. ItemReplicaInfo 与 Accumulator 布局校验
    EXPECT(sizeof(gdsf::game::ItemReplicaInfo) == 0x190, "ItemReplicaInfo == 0x190");
    EXPECT(sizeof(gdsf::game::CharAttrAccumBuf) == 0x340, "CharAttrAccumBuf == 0x340");
    EXPECT(sizeof(gdsf::game::CombatAttrAccumBuf) == 0x80, "CombatAttrAccumBuf == 0x80");
    EXPECT(sizeof(gdsf::game::SkillAttrAccumBuf) == 0x60, "SkillAttrAccumBuf == 0x60");

    // 4. 外部函数 ABI 结构体与常量版本校验（含 Replica 透传扩展）
    EXPECT(GDSF_EXT_ABI_VERSION == 3, "GDSF_EXT_ABI_VERSION == 3");
    GdsfItemViewV1 view{};
    view.structSize = sizeof(GdsfItemViewV1);
    EXPECT(view.structSize >= 64, "GdsfItemViewV1 size reasonable");
    EXPECT(sizeof(GdsfProviderDesc) >= 64, "GdsfProviderDesc size reasonable");
    EXPECT(sizeof(GdsfItemReplicaV1) >= 120, "GdsfItemReplicaV1 size reasonable");
    EXPECT(offsetof(GdsfExtElemV1, replica) >= 40, "GdsfExtElemV1::replica appended backwards-compatibly");

    // 4.5 writeMsvcString / freeReplica 短串与长串堆分配往返测试
    {
        gdsf::game::ItemReplicaInfo rep{};
        gdsf::game::initEmptyReplica(rep);
        gdsf::game::writeMsvcString(rep.baseRecord, "records/items/gearaccessories/necklaces/c053_necklace.dbr");
        gdsf::game::writeMsvcString(rep.prefixRecord, "short_pre");
        EXPECT(rep.baseRecord.cap >= 16 && rep.baseRecord.toStdString() == "records/items/gearaccessories/necklaces/c053_necklace.dbr",
               "writeMsvcString long heap string");
        EXPECT(rep.prefixRecord.cap == 15 && rep.prefixRecord.toStdString() == "short_pre",
               "writeMsvcString short SSO string");
        gdsf::game::freeReplica(rep);
        EXPECT(rep.baseRecord.size == 0 && rep.baseRecord.cap == 15, "freeReplica resets string");
    }

    // 5. FNV-1a 64-bit 规范化哈希：大小写与正反斜杠完全一致
    const uint64_t h1 = gdsf::vm::fnv1a64(gdsf::vm::normalizeRecordPath("records/items/gearhead/d001_head.dbr"));
    const uint64_t h2 = gdsf::vm::fnv1a64(gdsf::vm::normalizeRecordPath("RECORDS\\ITEMS\\GEARHEAD\\D001_HEAD.DBR"));
    EXPECT(h1 == h2 && h1 != 0, "fnv1a64 normalizeRecordPath slash & case normalization");

    // 6. GameEnumBridge 双向桥接与模拟新版本枚举重排测试（验证 VM 层与规则零修改免疫版本变动）
    {
        using namespace gdsf::game;
        const auto& def = activeEnumBridge();
        EXPECT(gameClassToGdsf(4, def) == gdsf_quality::kLegendary, "v1.3.1.2 Legendary -> canonical 4");
        EXPECT(gdsfQualityToGameClass(gdsf_quality::kLegendary, def) == 4, "canonical 4 -> v1.3.1.2 Legendary");
        EXPECT(gameClassToGdsf(17, def) == gdsf_quality::kMiDoubleRare, "v1.3.1.2 MI DR -> canonical 17");
        EXPECT(gameItemTypeToGdsf(2, def) == 2, "v1.3.1.2 Amulet -> canonical 2");
        EXPECT(gameWeaponTypeToGdsf(11, def) == 11, "v1.3.1.2 Shield -> canonical 11");
        EXPECT(gdsfCharAttrToGame(21, def) == 21, "canonical OA(21) -> v1.3.1.2 21");
        EXPECT(gdsfCombatAttrToGame(38, def) == 38, "canonical Armor(38) -> v1.3.1.2 38");
        EXPECT(gdsfDamageTypeToGame(2, def) == 2, "canonical DoT(2) -> v1.3.1.2 2");
        EXPECT(gdsfSkillAttrToGame(1, def) == 1, "canonical CDR(1) -> v1.3.1.2 1");

        // 模拟未来 Grim Dawn v1.4 把紫装枚举从 4 改成 3、史诗改成 4、项链改成 7、OA 改成 25、护甲改成 41
        GameEnumBridgeTable simV14 = makeGrimDawnV1312Bridge();
        simV14.gameClassToGdsf[3] = gdsf_quality::kLegendary;
        simV14.gameClassToGdsf[4] = gdsf_quality::kEpic;
        simV14.gdsfQualityToGameClass[gdsf_quality::kLegendary] = 3;
        simV14.gdsfQualityToGameClass[gdsf_quality::kEpic] = 4;
        simV14.gameItemTypeToGdsf[7] = 2;  // 项链改为游戏原始值 7
        simV14.gdsfCharAttrToGame[21] = 25;
        simV14.gdsfCombatAttrToGame[38] = 41;

        setActiveEnumBridgeForTest(&simV14);
        EXPECT(gameClassToGdsf(3) == gdsf_quality::kLegendary, "v1.4 raw 3 -> GDSF Legendary(4)");
        EXPECT(gameClassToGdsf(4) == gdsf_quality::kEpic, "v1.4 raw 4 -> GDSF Epic(3)");
        EXPECT(gdsfQualityToGameClass(gdsf_quality::kLegendary) == 3, "GDSF Legendary(4) -> v1.4 raw 3");
        EXPECT(gameItemTypeToGdsf(7) == 2, "v1.4 raw ItemType 7 -> GDSF Amulet(2)");
        EXPECT(gdsfCharAttrToGame(21) == 25, "GDSF OA(21) -> v1.4 raw 25");
        EXPECT(gdsfCombatAttrToGame(38) == 41, "GDSF Armor(38) -> v1.4 raw 41");
        setActiveEnumBridgeForTest(nullptr);

        EXPECT(gameClassToGdsf(4) == gdsf_quality::kLegendary, "restored default bridge after test");
    }

    std::printf("game_abi_tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
