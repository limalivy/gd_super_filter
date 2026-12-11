using System.Collections.Generic;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace GDSuperFilter.Core.Models;

/// <summary>
/// 完整的超级过滤器配置方案（对应 profiles/*.json）。
/// </summary>
public sealed class FilterProfile
{
    [JsonPropertyName("schemaVersion")] public int SchemaVersion { get; set; } = 2;
    [JsonPropertyName("id")] public string Id { get; set; } = "default";
    [JsonPropertyName("name")] public string Name { get; set; } = "默认方案";
    [JsonPropertyName("description")] public string Description { get; set; } = "";
    /// <summary>0=交由原版过滤, 1=强制显示, 2=强制隐藏</summary>
    [JsonPropertyName("fallbackMode")] public int FallbackMode { get; set; } = 0;
    [JsonPropertyName("rules")] public List<FilterRule> Rules { get; set; } = new();

    /// <summary>
    /// 规范化规则顺序：
    /// - 全部精准规则置于通用规则之前，并严格按规范化底材 DBR 字符串 Ordinal 升序排列（便于 Git diff review）；
    /// - 通用规则保持用户自定义的优先级顺序。
    /// </summary>
    public void SortPrecisionRulesCanonical()
    {
        var precision = new List<FilterRule>();
        var general = new List<FilterRule>();
        foreach (var r in Rules)
        {
            if (r.IsPrecision) precision.Add(r);
            else general.Add(r);
        }
        precision.Sort((a, b) => string.Compare(
            NormalizeDbrForSort(a.TargetBaseRecord),
            NormalizeDbrForSort(b.TargetBaseRecord),
            System.StringComparison.Ordinal));
        Rules.Clear();
        Rules.AddRange(precision);
        Rules.AddRange(general);
    }

    private static string NormalizeDbrForSort(string? path)
    {
        if (string.IsNullOrWhiteSpace(path)) return "";
        return path.Trim().Replace('\\', '/').ToLowerInvariant();
    }
}

/// <summary>
/// 过滤器分类：
/// - General（通用过滤器）：任意条件判断，严禁指定装备底材；
/// - Precision（精准过滤器）：强制锁定单一装备底材（不可删/不可后移/不可被 OR 绕过），且每个底材全方案唯一。
/// </summary>
public static class RuleCategories
{
    public const string General = "general";
    public const string Precision = "precision";
}

public sealed class FilterRule
{
    [JsonPropertyName("id")] public string Id { get; set; } = "";
    [JsonPropertyName("name")] public string Name { get; set; } = "新规则";
    [JsonPropertyName("enabled")] public bool Enabled { get; set; } = true;
    [JsonPropertyName("author")] public string Author { get; set; } = "";
    [JsonPropertyName("comment")] public string Comment { get; set; } = "";

    /// <summary>"general" | "precision"</summary>
    [JsonPropertyName("category")] public string Category { get; set; } = RuleCategories.General;

    /// <summary>精准过滤器锁定的唯一装备底材 DBR 路径（仅 Precision 有效）</summary>
    [JsonPropertyName("targetBaseRecord")] public string? TargetBaseRecord { get; set; }

    /// <summary>精准过滤器底材的人类可读名称快照（便于在无词典环境下也能显示）</summary>
    [JsonPropertyName("targetBaseName")] public string? TargetBaseName { get; set; }

    /// <summary>可选：规则级无递归纯计算公式声明（如 let score(e) = e.oa - e.da）</summary>
    [JsonPropertyName("formulas")] public List<FormulaDef>? Formulas { get; set; }

    /// <summary>v2/v3 多分支语句体（支持 if - else if - ... - else 与多种结果输出，强制短路）</summary>
    [JsonPropertyName("statements")] public List<StmtNode>? Statements { get; set; }

    // ---- v1 兼容字段（自动降级/升级读取旧规则 JSON，不破坏历史方案） ----
    [JsonPropertyName("stopOnMatch")] public bool StopOnMatch { get; set; } = true;
    [JsonPropertyName("condition")] public ExprNode? Condition { get; set; }
    [JsonPropertyName("action")] public RuleAction? Action { get; set; }
    [JsonPropertyName("blocklyWorkspace")] public JsonElement? BlocklyWorkspace { get; set; }

    [JsonIgnore]
    public bool IsPrecision => string.Equals(Category, RuleCategories.Precision, System.StringComparison.OrdinalIgnoreCase);

    /// <summary>获取有效语句列表（若显式存在 Statements 列表（含空规则）则原样返回；仅旧版 v1 单条件规则自动升级包装）</summary>
    public List<StmtNode> GetEffectiveStatements()
    {
        if (Statements != null)
            return Statements;

        if (Condition == null && Action == null)
            return new List<StmtNode>();

        var act = Action ?? new RuleAction { Visibility = 1 };
        var resStmt = new StmtNode { Kind = "result", Action = act, StopOnMatch = StopOnMatch };
        if (Condition == null || (Condition.Kind == "const_bool" && Condition.BoolVal))
            return new List<StmtNode> { resStmt };

        return new List<StmtNode>
        {
            new()
            {
                Kind = "if_chain",
                Branches = new List<IfBranch>
                {
                    new() { Condition = Condition, Body = new List<StmtNode> { resStmt } }
                }
            }
        };
    }
}

/// <summary>
/// 控制流与结果输出语句节点：
/// - "if_chain": if (Branches[0]) ... else if (Branches[1]) ... else (ElseBody)
/// - "result":   输出动作（显隐/光柱/小地图/音效），默认立即短路终止
/// </summary>
public sealed class StmtNode
{
    [JsonPropertyName("kind")] public string Kind { get; set; } = "result";

    // if_chain
    [JsonPropertyName("branches")] public List<IfBranch>? Branches { get; set; }
    [JsonPropertyName("elseBody")] public List<StmtNode>? ElseBody { get; set; }

    // result
    [JsonPropertyName("action")] public RuleAction? Action { get; set; }
    [JsonPropertyName("stopOnMatch")] public bool StopOnMatch { get; set; } = true;
}

public sealed class IfBranch
{
    [JsonPropertyName("condition")] public ExprNode? Condition { get; set; }
    [JsonPropertyName("body")] public List<StmtNode> Body { get; set; } = new();
}

public sealed class RuleAction
{
    /// <summary>0=原版, 1=显示, 2=隐藏</summary>
    [JsonPropertyName("visibility")] public int Visibility { get; set; } = 1;
    /// <summary>0=保持默认, 1=无, 2=Epic, 3=Legendary, 4=DoubleRare, 5=MIDoubleRare, 6=AscendedDR</summary>
    [JsonPropertyName("beam")] public int Beam { get; set; } = 0;
    /// <summary>0=保持默认, 1=无, 2=Epic, 3=Legendary, 4=DoubleRare, 5=MIDoubleRare</summary>
    [JsonPropertyName("minimap")] public int Minimap { get; set; } = 0;
    /// <summary>0=保持默认, 1=静音, 2=Legendary, 3=DoubleRare, 4=MIDoubleRare</summary>
    [JsonPropertyName("sound")] public int Sound { get; set; } = 0;
    [JsonPropertyName("color")] public int Color { get; set; } = 0;
}

/// <summary>
/// 规则级无递归纯计算公式定义：let name(param) = body
/// </summary>
public sealed class FormulaDef
{
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("param")] public string Param { get; set; } = "e";
    [JsonPropertyName("body")] public ExprNode Body { get; set; } = new();
}

/// <summary>
/// 规则条件表达式 AST 节点（强类型、无循环、自动短路、支持统一 number、外部函数透传与受限集合聚合）。
/// </summary>
public sealed class ExprNode
{
    [JsonPropertyName("kind")] public string Kind { get; set; } = "const_bool";

    // 常量值（v3 统一数值 numVal；兼容历史 Blockly 发送的 intVal/floatVal）
    [JsonPropertyName("boolVal")] public bool BoolVal { get; set; }
    [JsonPropertyName("intVal")] public int IntVal { get; set; }
    [JsonPropertyName("floatVal")] public float FloatVal { get; set; }
    [JsonPropertyName("numVal")] public double NumVal { get; set; }
    [JsonPropertyName("strVal")] public string? StrVal { get; set; }

    /// <summary>数据源上下文槽：0 = 当前掉落装备 item，1 = 聚合遍历元素 x / let 公式参数 e</summary>
    [JsonPropertyName("ctxSlot")] public int CtxSlot { get; set; }

    /// <summary>Lambda 参数名（仅 agg_ext 节点有效，如 "x"）</summary>
    [JsonPropertyName("paramName")] public string? ParamName { get; set; }

    // 逻辑 / 比较 / 数学运算
    [JsonPropertyName("op")] public string? Op { get; set; }
    [JsonPropertyName("left")] public ExprNode? Left { get; set; }
    [JsonPropertyName("right")] public ExprNode? Right { get; set; }
    [JsonPropertyName("child")] public ExprNode? Child { get; set; }
    [JsonPropertyName("children")] public List<ExprNode>? Children { get; set; }

    // 装备特征 / 属性参数
    [JsonPropertyName("flagId")] public int FlagId { get; set; }
    [JsonPropertyName("recordKind")] public int RecordKind { get; set; }
    [JsonPropertyName("records")] public List<string>? Records { get; set; }
    /// <summary>跨语言稳定语义引用（如 ARZ TagKey 或短路径），用于离线无损往返 .gdsf</summary>
    [JsonPropertyName("refTokens")] public List<string>? RefTokens { get; set; }
    /// <summary>可选：人类可读显示标签（如「元素使者的」「强化 死亡护卫」）</summary>
    [JsonPropertyName("displayLabel")] public string? DisplayLabel { get; set; }
    [JsonPropertyName("attrType")] public int AttrType { get; set; }
    [JsonPropertyName("mode")] public int Mode { get; set; }
    [JsonPropertyName("domain")] public int Domain { get; set; }
    [JsonPropertyName("combatType")] public int CombatType { get; set; }
    [JsonPropertyName("dmgType")] public int DmgType { get; set; } = 1;
    [JsonPropertyName("skillType")] public int SkillType { get; set; }
    [JsonPropertyName("isMod")] public int IsMod { get; set; }
    [JsonPropertyName("field")] public int Field { get; set; }

    // 伤害转化与技能/专精加成
    [JsonPropertyName("scope")] public int Scope { get; set; }         // 0=角色自身, 1=宠物加成
    [JsonPropertyName("fromType")] public int FromType { get; set; }
    [JsonPropertyName("toType")] public int ToType { get; set; }
    [JsonPropertyName("augmentMode")] public int AugmentMode { get; set; } // 0=allSkills, 1=masterySet, 2=skillSet, 3=hasSkillModSet

    // 外部函数透传调用
    [JsonPropertyName("providerId")] public string? ProviderId { get; set; }
    [JsonPropertyName("fnName")] public string? FnName { get; set; }
    [JsonPropertyName("returnType")] public string? ReturnType { get; set; }
    [JsonPropertyName("argTypes")] public List<string>? ArgTypes { get; set; }
    [JsonPropertyName("args")] public List<ExprNode>? Args { get; set; }
}
