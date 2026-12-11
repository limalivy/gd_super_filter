using System.Collections.Generic;
using System.Text.Json.Serialization;
using GDSuperFilter.Core.Models;
using GDSuperFilter.Core.Services;

namespace GDSuperFilter.Core.Compiler;

public sealed class CompileDiagnostic
{
    [JsonPropertyName("isError")] public bool IsError { get; init; } = true;
    [JsonPropertyName("ruleIndex")] public int RuleIndex { get; init; } = -1;
    [JsonPropertyName("ruleName")] public string RuleName { get; init; } = "";
    [JsonPropertyName("message")] public string Message { get; init; } = "";
}

public sealed class CompileResult
{
    public bool Success => Errors.Count == 0 && Bytecode != null;
    public byte[]? Bytecode { get; init; }
    public int EnabledRuleCount { get; init; }
    public int PrecisionRuleCount { get; init; }
    public int GeneralRuleCount { get; init; }
    public int MaxStackDepth { get; init; }
    public int RecordSetCount { get; init; }
    public int ExtImportCount { get; init; }
    public List<CompileDiagnostic> Errors { get; } = new();
    public List<CompileDiagnostic> Warnings { get; } = new();
}

/// <summary>
/// 规则编译器薄门面：
/// 所有静态约束、类型检查与 .sfbin 字节码生成 100% 透传给 GDSuperFilter.dll 内的纯 C++17 编译器执行。
/// 字节码格式演进完全封闭在运行库 DLL 内部，桌面端零耦合。
/// </summary>
public sealed class RuleCompiler
{
    private readonly IEnumerable<ProviderManifest>? _manifests;
    private readonly ItemCatalog? _catalog;

    public RuleCompiler(IEnumerable<ProviderManifest>? manifests = null, ItemCatalog? catalog = null)
    {
        _manifests = manifests;
        _catalog = catalog;
    }

    public CompileResult Compile(FilterProfile profile) =>
        NativeRuntimeBridge.CompileProfile(profile, _manifests, _catalog);

    public CompileResult CompileGdsf(string gdsfText) =>
        NativeRuntimeBridge.CompileGdsfText(gdsfText, _manifests, _catalog);
}
