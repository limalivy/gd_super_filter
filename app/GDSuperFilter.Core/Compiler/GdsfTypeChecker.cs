using System;
using System.Collections.Generic;
using GDSuperFilter.Core.Models;
using GDSuperFilter.Core.Services;

namespace GDSuperFilter.Core.Compiler;

/// <summary>
/// 规则静态类型检查薄门面：直接透传调用 GDSuperFilter.dll 内的纯 C++17 类型检查器。
/// </summary>
public static class GdsfTypeChecker
{
    public static void CheckRule(
        FilterRule rule,
        IReadOnlyDictionary<string, ProviderManifest>? providers,
        Action<string> addError)
    {
        NativeRuntimeBridge.CheckRule(rule, providers?.Values, addError);
    }
}
