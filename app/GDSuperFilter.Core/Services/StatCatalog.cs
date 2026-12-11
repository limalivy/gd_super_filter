using System;
using System.Collections.Generic;
using System.Linq;

namespace GDSuperFilter.Core.Services;

public sealed record NamedId(int Id, string LabelZh, string LabelEn, string? Keyword = null);

/// <summary>
/// 100% 由 GDSuperFilter.dll 导出的权威 RuntimeSchema 动态驱动的枚举目录。
/// 彻底移除 C# 端硬编码的 Grim Dawn 枚举常量，确保游戏更新时仅需更新 DLL。
/// </summary>
public static class StatCatalog
{
    private static bool _loaded;
    private static IReadOnlyList<NamedId> _itemClassifications = Array.Empty<NamedId>();
    private static IReadOnlyList<NamedId> _itemTypes = Array.Empty<NamedId>();
    private static IReadOnlyList<NamedId> _weaponTypes = Array.Empty<NamedId>();
    private static IReadOnlyList<NamedId> _itemFlags = Array.Empty<NamedId>();
    private static IReadOnlyList<NamedId> _visibilityOptions = Array.Empty<NamedId>();
    private static IReadOnlyList<NamedId> _beamOptions = Array.Empty<NamedId>();
    private static IReadOnlyList<NamedId> _minimapOptions = Array.Empty<NamedId>();
    private static IReadOnlyList<NamedId> _soundOptions = Array.Empty<NamedId>();

    private static void EnsureLoaded()
    {
        if (!_loaded)
            RefreshFromSchema(NativeRuntimeBridge.CurrentSchema);
    }

    public static void RefreshFromSchema(RuntimeSchema schema)
    {
        static IReadOnlyList<NamedId> BuildIntEnum(RuntimeSchema s, string enumName)
        {
            var list = new List<NamedId>();
            foreach (var opt in s.GetEnum(enumName))
            {
                if (int.TryParse(opt.Value, out int id))
                    list.Add(new NamedId(id, opt.LabelZh, opt.LabelEn, opt.Keyword));
            }
            return list;
        }

        _itemClassifications = BuildIntEnum(schema, "quality");
        _itemTypes = BuildIntEnum(schema, "item_type");
        _weaponTypes = BuildIntEnum(schema, "weapon_type");
        _itemFlags = BuildIntEnum(schema, "flag");
        _visibilityOptions = BuildIntEnum(schema, "visibility");
        _beamOptions = BuildIntEnum(schema, "beam");
        _minimapOptions = BuildIntEnum(schema, "minimap");
        _soundOptions = BuildIntEnum(schema, "sound");
        _loaded = true;
    }

    public static IReadOnlyList<NamedId> ItemClassifications { get { EnsureLoaded(); return _itemClassifications; } }
    public static IReadOnlyList<NamedId> ItemTypes { get { EnsureLoaded(); return _itemTypes; } }
    public static IReadOnlyList<NamedId> WeaponTypes { get { EnsureLoaded(); return _weaponTypes; } }
    public static IReadOnlyList<NamedId> ItemFlags { get { EnsureLoaded(); return _itemFlags; } }
    public static IReadOnlyList<NamedId> VisibilityOptions { get { EnsureLoaded(); return _visibilityOptions; } }
    public static IReadOnlyList<NamedId> BeamOptions { get { EnsureLoaded(); return _beamOptions; } }
    public static IReadOnlyList<NamedId> MinimapOptions { get { EnsureLoaded(); return _minimapOptions; } }
    public static IReadOnlyList<NamedId> SoundOptions { get { EnsureLoaded(); return _soundOptions; } }

    public static string GetKeyword(IReadOnlyList<NamedId> options, int id, string fallback) =>
        options.FirstOrDefault(x => x.Id == id)?.Keyword ?? fallback;

    public static int FindByKeyword(IReadOnlyList<NamedId> options, string keyword, int fallback = -1)
    {
        var hit = options.FirstOrDefault(x =>
            !string.IsNullOrEmpty(x.Keyword) &&
            string.Equals(x.Keyword, keyword, StringComparison.OrdinalIgnoreCase));
        return hit != null ? hit.Id : fallback;
    }

    /// <summary>
    /// 解析 .gdsf 表达式中的语义枚举常量（由运行库 DLL Schema 的 quality / item_type / weapon_type 关键字动态驱动）。
    /// </summary>
    public static bool TryResolveExprEnumKeyword(string keyword, out int canonicalId)
    {
        EnsureLoaded();
        canonicalId = -1;
        if (string.IsNullOrWhiteSpace(keyword)) return false;

        int id = FindByKeyword(_itemClassifications, keyword, -1);
        if (id >= 0) { canonicalId = id; return true; }

        id = FindByKeyword(_itemTypes, keyword, -1);
        if (id >= 0) { canonicalId = id; return true; }

        id = FindByKeyword(_weaponTypes, keyword, -1);
        if (id >= 0) { canonicalId = id; return true; }

        return false;
    }
}
