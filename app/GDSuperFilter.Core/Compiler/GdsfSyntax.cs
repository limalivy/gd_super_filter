using System.Collections.Generic;
using GDSuperFilter.Core.Models;
using GDSuperFilter.Core.Services;

namespace GDSuperFilter.Core.Compiler;

public sealed class GdsfParseResult<T>
{
    public bool Success => Errors.Count == 0 && Value != null;
    public T? Value { get; init; }
    public List<string> Errors { get; } = new();
}

/// <summary>
/// .gdsf 规则文本解析与格式化薄门面：
/// 100% 透传调用 GDSuperFilter.dll 内的纯 C++17 语法前端与静态类型检查器，
/// 彻底消除 C# 端第二套语法解析器与版本漂移。
/// </summary>
public static class GdsfSyntax
{
    public static string FormatProfile(FilterProfile profile, ItemCatalog? catalog = null) =>
        NativeRuntimeBridge.FormatProfile(profile, catalog);

    public static string FormatRule(FilterRule rule, ItemCatalog? catalog = null) =>
        NativeRuntimeBridge.FormatRule(rule, catalog);

    public static GdsfParseResult<FilterProfile> ParseProfile(string source, ItemCatalog? catalog = null, string defaultId = "default") =>
        NativeRuntimeBridge.ParseProfile(source, catalog, defaultId);

    public static GdsfParseResult<List<FilterRule>> ParseRules(string source, ItemCatalog? catalog = null) =>
        NativeRuntimeBridge.ParseRules(source, catalog);
}
