using System;
using System.Collections.Generic;
using GDSuperFilter.Core.Services;

namespace GDSuperFilter.Core.Compiler;

/// <summary>
/// 虚拟只读 item Map 元数据视图（100% 由 GDSuperFilter.dll 权威 Schema 动态驱动）。
/// 属性键解析与反格式化已全面下沉至 GDSuperFilter.dll（native/src/vm/gdsf_typechecker.cpp）。
/// </summary>
public static class StatRegistry
{
    public sealed record PropDef(
        string Key,
        string ValueType,
        string Binding,
        int A,
        int B,
        int C,
        string LabelZh,
        string LabelEn,
        string Group);

    private static readonly object LockObj = new();
    private static Dictionary<string, PropDef> _byKey = new(StringComparer.Ordinal);
    private static bool _loaded;

    private static void EnsureLoaded()
    {
        if (_loaded) return;
        RefreshFromSchema(NativeRuntimeBridge.CurrentSchema);
    }

    public static void RefreshFromSchema(RuntimeSchema schema)
    {
        var byKey = new Dictionary<string, PropDef>(StringComparer.Ordinal);
        if (schema?.Properties != null)
        {
            foreach (var p in schema.Properties)
            {
                if (string.IsNullOrWhiteSpace(p.Key)) continue;
                byKey[p.Key] = new PropDef(
                    p.Key,
                    string.IsNullOrWhiteSpace(p.ValueType) ? "number" : p.ValueType,
                    p.Binding ?? "",
                    p.A, p.B, p.C,
                    p.LabelZh ?? "",
                    p.LabelEn ?? "",
                    p.Group ?? "");
            }
        }
        lock (LockObj)
        {
            _byKey = byKey;
            _loaded = true;
        }
    }

    public static IReadOnlyCollection<string> AllCanonicalKeys { get { EnsureLoaded(); return _byKey.Keys; } }
    public static IReadOnlyCollection<PropDef> AllPropDefs { get { EnsureLoaded(); return _byKey.Values; } }

    public static bool TryGetPropDesc(string key, out PropDef def)
    {
        EnsureLoaded();
        return _byKey.TryGetValue(key, out def!);
    }
}
