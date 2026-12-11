using System;
using System.Collections.Generic;
using GDSuperFilter.Core.Services;

namespace GDSuperFilter.Core.Compiler;

public sealed class SimulatedItem
{
    public int Classification { get; set; } = 4;
    public int DropClassification { get; set; } = 4;
    public int ItemType { get; set; }
    public int WeaponType { get; set; }
    public int ItemLevel { get; set; } = 94;
    public int ReqLevel { get; set; } = 94;
    public bool[] Flags { get; } = new bool[10];
    public string BaseRecord { get; set; } = "";
    public string PrefixRecord { get; set; } = "";
    public string SuffixRecord { get; set; } = "";
    public string SetRecord { get; set; } = "";
    public string AscendantRecord { get; set; } = "";
    public Dictionary<(int attrType, int mode), float> CharStats { get; } = new();
    public Dictionary<(int domain, int combatType, int dmgType), float> CombatStats { get; } = new();
    public Dictionary<(int skillType, int isMod), float> SkillStats { get; } = new();
    public float[] ShieldStats { get; } = new float[4];

    // 宠物加成 / 伤害转化 / 技能与专精加成模拟数据
    public Dictionary<(int attrType, int mode), float> PetCharStats { get; } = new();
    public Dictionary<(int domain, int combatType, int dmgType), float> PetCombatStats { get; } = new();
    public Dictionary<(int scope, int fromType, int toType), float> Conversions { get; } = new();
    public Dictionary<int, float> RacialDamage { get; } = new();
    /// <summary>直接按权威 Schema 属性键赋值（如 "oa": 80, "res.fire": 35），避免 C# 端硬编码数字元组</summary>
    public Dictionary<string, double> PropStats { get; } = new(StringComparer.Ordinal);
    public int AllSkillAugment { get; set; }
    public Dictionary<string, int> MasteryAugments { get; } = new(StringComparer.OrdinalIgnoreCase);
    public Dictionary<string, int> SkillAugments { get; } = new(StringComparer.OrdinalIgnoreCase);
    public HashSet<string> SkillModifiers { get; } = new(StringComparer.OrdinalIgnoreCase);

    /// <summary>模拟外部函数返回值：key = "providerId.fnName"，value 为 object(bool/int/float/double/string) 或 null(Unknown)</summary>
    public Dictionary<string, object?> MockExtValues { get; } = new(StringComparer.OrdinalIgnoreCase);
    public HashSet<string> ReadyProviders { get; } = new(StringComparer.OrdinalIgnoreCase);
    /// <summary>模拟动态虚拟属性返回值：key = 属性键名（用于 dyn:* / LOAD_PROP_HASH）</summary>
    public Dictionary<string, object?> MockDynamicProps { get; } = new(StringComparer.Ordinal);
    /// <summary>模拟外部装备集合：key = "providerId.collectionFnName" -> 仓库中的模拟装备列表（用于 AGG_EXT 测试）</summary>
    public Dictionary<string, List<SimulatedItem>> MockExtCollections { get; } = new(StringComparer.OrdinalIgnoreCase);
}

public sealed class SimulationDecision
{
    public bool Matched { get; set; }
    public int MatchedRuleIndex { get; set; } = -1;
    public int Visibility { get; set; }
    public int Beam { get; set; }
    public int Minimap { get; set; }
    public int Sound { get; set; }
    public int Color { get; set; }
    public int InstructionsExecuted { get; set; }
    public int StatReads { get; set; }
}

/// <summary>
/// 桌面端规则模拟器门面：直接透传调用 GDSuperFilter.dll 中的真实 C++17 Verifier + VM，
/// 彻底消除 C# 重复实现导致的语义漂移。
/// </summary>
public static class RuleSimulator
{
    public static SimulationDecision Execute(byte[] sfbin, SimulatedItem item) =>
        NativeRuntimeBridge.SimulateSfbin(sfbin, item);
}
