using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace GDSuperFilter.Core.Services;

public sealed class CatalogEntry
{
    /// <summary>跨语言绝对稳定键（词缀为 ARZ 原生 ItemNameTag/lootRandomizerName；底材/套装/技能为规范化短路径）</summary>
    [JsonPropertyName("tagKey")] public string TagKey { get; set; } = "";

    /// <summary>主记录路径（底材/套装为唯一 DBR；合并后的前后缀为首个代表路径）</summary>
    [JsonPropertyName("recordPath")] public string RecordPath { get; set; } = "";

    /// <summary>全部关联的 DBR 路径（合并后的前后缀含全部等级段/部位/子变体路径，编译时全部写入哈希集合）</summary>
    [JsonPropertyName("recordPaths")] public List<string> RecordPaths { get; set; } = new();

    /// <summary>base | prefix | suffix | set</summary>
    [JsonPropertyName("kind")] public string Kind { get; set; } = "base";
    [JsonPropertyName("nameZh")] public string NameZh { get; set; } = "";
    [JsonPropertyName("nameEn")] public string NameEn { get; set; } = "";
    [JsonPropertyName("classification")] public string Classification { get; set; } = "";
    [JsonPropertyName("itemLevel")] public int ItemLevel { get; set; }
    [JsonPropertyName("sourcePack")] public string SourcePack { get; set; } = "";

    [JsonIgnore]
    public int VariantCount => RecordPaths.Count > 0 ? RecordPaths.Count : (string.IsNullOrEmpty(RecordPath) ? 0 : 1);

    [JsonIgnore]
    public string PrimaryName =>
        !string.IsNullOrEmpty(NameZh) ? NameZh
        : !string.IsNullOrEmpty(NameEn) ? NameEn
        : Path.GetFileNameWithoutExtension(RecordPath);

    [JsonIgnore]
    public string DisplayTitle
    {
        get
        {
            string baseTitle = !string.IsNullOrEmpty(NameZh) && !string.IsNullOrEmpty(NameEn) &&
                               !string.Equals(NameZh, NameEn, StringComparison.OrdinalIgnoreCase)
                ? $"{NameZh} ({NameEn})"
                : PrimaryName;
            if (Kind == "base" && ItemLevel > 0)
                return $"{baseTitle} [Lv{ItemLevel}]";
            if ((Kind == "prefix" || Kind == "suffix") && VariantCount > 1)
                return $"{baseTitle} [{VariantCount}变体]";
            return baseTitle;
        }
    }

    [JsonIgnore]
    public string ShortLabel
    {
        get
        {
            if (Kind == "base" && ItemLevel > 0)
                return $"{PrimaryName} (Lv{ItemLevel})";
            return PrimaryName;
        }
    }
}

public sealed class ItemCatalog
{
    public const int CurrentSchemaVersion = 6;

    [JsonPropertyName("schemaVersion")] public int SchemaVersion { get; set; } = CurrentSchemaVersion;
    [JsonPropertyName("gameDir")] public string GameDir { get; set; } = "";
    [JsonPropertyName("builtAtUtc")] public DateTime BuiltAtUtc { get; set; } = DateTime.UtcNow;
    [JsonPropertyName("entries")] public List<CatalogEntry> Entries { get; set; } = new();

    private Dictionary<string, CatalogEntry>? _pathIndex;
    private Dictionary<(string Kind, string TagKey), CatalogEntry>? _tagIndex;
    private string? _cachedExpandMapJson;
    private int _cachedExpandEntryCount = -1;

    /// <summary>
    /// 生成传递给 GDSuperFilter.dll 编译/解析/格式化接口的轻量词典展开映射 JSON（不含冗余展示字段）。
    /// </summary>
    public string ToExpandMapJson()
    {
        if (_cachedExpandMapJson != null && _cachedExpandEntryCount == Entries.Count)
            return _cachedExpandMapJson;

        var tagToPaths = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
        var pathToTag = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var pathToDisplayName = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var pathToDisplayNameLevel = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

        foreach (var e in Entries)
        {
            string kind = (e.Kind ?? "base").ToLowerInvariant();
            var paths = new List<string>();
            if (e.RecordPaths != null && e.RecordPaths.Count > 0)
            {
                foreach (var p in e.RecordPaths)
                {
                    string np = ArzArcReader.NormalizePath(p);
                    if (!string.IsNullOrEmpty(np)) paths.Add(np);
                }
            }
            else if (!string.IsNullOrWhiteSpace(e.RecordPath))
            {
                string np = ArzArcReader.NormalizePath(e.RecordPath);
                if (!string.IsNullOrEmpty(np)) paths.Add(np);
            }
            if (paths.Count == 0) continue;

            if (!string.IsNullOrWhiteSpace(e.TagKey))
                tagToPaths[$"{kind}:{e.TagKey.Trim().ToLowerInvariant()}"] = paths;

            string? compactTok = null;
            if ((kind == "prefix" || kind == "suffix") && !string.IsNullOrWhiteSpace(e.TagKey))
                compactTok = e.TagKey.Trim();
            else if (kind == "skill" && !string.IsNullOrWhiteSpace(e.RecordPath))
                compactTok = ToShortDbrPath(e.RecordPath, kind);

            string disp = e.PrimaryName;
            string dispLvl = e.ShortLabel;

            foreach (var p in paths)
            {
                if (!string.IsNullOrEmpty(compactTok))
                    pathToTag[$"{kind}:{p}"] = compactTok;
                if (!string.IsNullOrEmpty(disp))
                {
                    pathToDisplayName[p] = disp;
                    pathToDisplayNameLevel[p] = dispLvl;
                }
            }
        }

        var payload = new
        {
            tagToPaths,
            pathToTag,
            pathToDisplayName,
            pathToDisplayNameLevel,
        };
        _cachedExpandMapJson = JsonSerializer.Serialize(payload);
        _cachedExpandEntryCount = Entries.Count;
        return _cachedExpandMapJson;
    }

    public static string ToShortDbrPath(string fullPath, string kind = "base")
    {
        string norm = ArzArcReader.NormalizePath(fullPath);
        if (string.IsNullOrEmpty(norm)) return "";
        string prefix = (kind == "skill" || kind == "mastery") ? "records/skills/" : "records/items/";
        if (norm.StartsWith(prefix, StringComparison.Ordinal) && norm.EndsWith(".dbr", StringComparison.Ordinal))
            return norm.Substring(prefix.Length, norm.Length - prefix.Length - 4);
        return norm;
    }

    public static string ExpandShortDbrPath(string token, string kind = "base")
    {
        string norm = ArzArcReader.NormalizePath(token);
        if (string.IsNullOrEmpty(norm)) return "";
        if (norm.StartsWith("records/", StringComparison.Ordinal) || norm.EndsWith(".dbr", StringComparison.Ordinal))
            return norm;
        string prefix = (kind == "skill" || kind == "mastery") ? "records/skills/" : "records/items/";
        return prefix + norm + ".dbr";
    }

    public void EnsureIndex()
    {
        if (_pathIndex != null && _tagIndex != null) return;
        var map = new Dictionary<string, CatalogEntry>(StringComparer.OrdinalIgnoreCase);
        var tmap = new Dictionary<(string Kind, string TagKey), CatalogEntry>();
        foreach (var e in Entries)
        {
            if (!string.IsNullOrEmpty(e.RecordPath))
                map[ArzArcReader.NormalizePath(e.RecordPath)] = e;
            foreach (var p in e.RecordPaths)
            {
                string norm = ArzArcReader.NormalizePath(p);
                if (!string.IsNullOrEmpty(norm))
                    map[norm] = e;
            }
            if (!string.IsNullOrEmpty(e.TagKey))
                tmap[(e.Kind.ToLowerInvariant(), e.TagKey.ToLowerInvariant())] = e;
        }
        _pathIndex = map;
        _tagIndex = tmap;
    }

    public CatalogEntry? FindByTagKey(string kind, string? tagKey)
    {
        if (string.IsNullOrWhiteSpace(tagKey)) return null;
        EnsureIndex();
        return _tagIndex!.TryGetValue((kind.ToLowerInvariant(), tagKey.Trim().ToLowerInvariant()), out var entry)
            ? entry
            : null;
    }

    /// <summary>
    /// 将 .gdsf 中的跨语言稳定语义引用（ARZ TagKey 或短 DBR 路径）展开为完整规范化 DBR 路径列表。
    /// 若本地词典中存在对应词缀/技能组则返回该组全部变体路径；否则按短路径还原为单条 DBR 路径。
    /// </summary>
    public List<string> ExpandSemanticRef(string kind, string token)
    {
        if (string.IsNullOrWhiteSpace(token)) return new List<string>();
        string trimmed = token.Trim();
        var byTag = FindByTagKey(kind, trimmed);
        if (byTag != null)
            return byTag.RecordPaths.Count > 0 ? new List<string>(byTag.RecordPaths) : new List<string> { byTag.RecordPath };

        string fullPath = ExpandShortDbrPath(trimmed, kind);
        var byPath = FindByRecordPath(fullPath);
        if (byPath != null && (kind == "prefix" || kind == "suffix" || kind == "skill"))
            return byPath.RecordPaths.Count > 0 ? new List<string>(byPath.RecordPaths) : new List<string> { byPath.RecordPath };

        return new List<string> { fullPath };
    }

    /// <summary>
    /// 将一组 DBR 路径收敛为去重后的跨语言稳定语义引用列表（用于 .gdsf 格式化输出）。
    /// </summary>
    public List<string> CompactToSemanticRefs(string kind, IEnumerable<string>? recordPaths)
    {
        var result = new List<string>();
        if (recordPaths == null) return result;
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var raw in recordPaths)
        {
            if (string.IsNullOrWhiteSpace(raw)) continue;
            string norm = ArzArcReader.NormalizePath(raw);
            var entry = FindByRecordPath(norm);
            string token;
            if (entry != null && !string.IsNullOrEmpty(entry.TagKey) && (kind == "prefix" || kind == "suffix"))
                token = entry.TagKey;
            else if (entry != null && kind == "skill" && !string.IsNullOrEmpty(entry.RecordPath))
                token = ToShortDbrPath(entry.RecordPath, kind);
            else
                token = ToShortDbrPath(norm, kind);

            if (seen.Add(token))
                result.Add(token);
        }
        result.Sort(StringComparer.Ordinal);
        return result;
    }

    public CatalogEntry? FindByRecordPath(string? recordPath)
    {
        if (string.IsNullOrWhiteSpace(recordPath)) return null;
        EnsureIndex();
        return _pathIndex!.TryGetValue(ArzArcReader.NormalizePath(recordPath), out var entry) ? entry : null;
    }

    /// <summary>
    /// 将任意 DBR 路径直接转化为人类可读的装备/词缀名称（例如 records/items/gearaccessories/necklaces/c053_necklace.dbr -> 强化 死亡护卫）。
    /// </summary>
    public string ResolveDisplayName(string? recordPath, bool includeLevel = false)
    {
        if (string.IsNullOrWhiteSpace(recordPath)) return "未选择";
        var entry = FindByRecordPath(recordPath);
        if (entry != null)
            return includeLevel ? entry.ShortLabel : entry.PrimaryName;
        return Path.GetFileNameWithoutExtension(recordPath);
    }

    /// <summary>
    /// 将一组 DBR 路径（可能是合并词缀的多条变体路径）去重并转化为友好显示名（如「元素使者的」）。
    /// </summary>
    public string ResolveGroupLabel(IEnumerable<string>? recordPaths)
    {
        if (recordPaths == null) return "未选择";
        var names = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var p in recordPaths)
        {
            if (string.IsNullOrWhiteSpace(p)) continue;
            string name = ResolveDisplayName(p, includeLevel: false);
            if (seen.Add(name))
                names.Add(name);
        }
        if (names.Count == 0) return "未选择";
        if (names.Count <= 3) return string.Join("、", names);
        return $"{string.Join("、", names.Take(3))} 等{names.Count}项";
    }

    public IEnumerable<CatalogEntry> Search(string query, string? kindFilter = null, int limit = int.MaxValue)
    {
        IEnumerable<CatalogEntry> src = Entries;
        if (!string.IsNullOrWhiteSpace(kindFilter) && kindFilter != "all")
            src = src.Where(e => string.Equals(e.Kind, kindFilter, StringComparison.OrdinalIgnoreCase));

        if (!string.IsNullOrWhiteSpace(query))
        {
            string[] terms = query.Trim().Split(' ', StringSplitOptions.RemoveEmptyEntries);
            src = src.Where(e => terms.All(t =>
                e.NameZh.Contains(t, StringComparison.OrdinalIgnoreCase) ||
                e.NameEn.Contains(t, StringComparison.OrdinalIgnoreCase) ||
                e.RecordPath.Contains(t, StringComparison.OrdinalIgnoreCase) ||
                e.Classification.Contains(t, StringComparison.OrdinalIgnoreCase) ||
                (e.ItemLevel > 0 && e.ItemLevel.ToString().Contains(t, StringComparison.Ordinal))));
        }

        return limit > 0 && limit < int.MaxValue ? src.Take(limit) : src;
    }
}

/// <summary>
/// 离线读取本体 + GDX1~3 数据库与中英文文本包，自动合并同类前后缀变体并剔除非掉落杂项。
/// </summary>
public static class CatalogService
{
    private static readonly JsonSerializerOptions JsonOpts = new() { WriteIndented = false };

    public static string GetCachePath() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter", "catalog_cache.json");

    public static string GetExpandMapPath() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter", "catalog_expand_map.json");

    public static ItemCatalog? LoadCache(string? cachePath = null)
    {
        string path = cachePath ?? GetCachePath();
        if (!File.Exists(path)) return null;
        try
        {
            var cat = JsonSerializer.Deserialize<ItemCatalog>(File.ReadAllText(path));
            if (cat == null || cat.SchemaVersion != ItemCatalog.CurrentSchemaVersion)
                return null; // 旧版本未合并词缀的缓存自动失效重建
            cat.EnsureIndex();
            return cat;
        }
        catch
        {
            return null;
        }
    }

    public static void SaveCache(ItemCatalog catalog, string? cachePath = null)
    {
        string path = cachePath ?? GetCachePath();
        string dir = Path.GetDirectoryName(path)!;
        Directory.CreateDirectory(dir);
        string tmp = path + ".tmp";
        File.WriteAllText(tmp, JsonSerializer.Serialize(catalog, JsonOpts));
        File.Move(tmp, path, overwrite: true);

        // 同步导出轻量 catalog_expand_map.json，供 GDSuperFilter.dll 游戏内直编 .gdsf 热重载使用
        string mapPath = Path.Combine(dir, "catalog_expand_map.json");
        string mapTmp = mapPath + ".tmp";
        File.WriteAllText(mapTmp, catalog.ToExpandMapJson());
        File.Move(mapTmp, mapPath, overwrite: true);
    }

    public static ItemCatalog BuildFromGameDirectory(string gameDir)
    {
        var tagsEn = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var tagsZh = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

        // 自动发现本体 + 所有 gdx* 资料片目录（无需硬编码 gdx1/gdx2/gdx3，未来 gdx4 零改动自动适配）
        var packDirs = new List<(string PackName, string RootDir)> { ("Base", gameDir) };
        if (Directory.Exists(gameDir))
        {
            var gdxDirs = Directory.EnumerateDirectories(gameDir, "gdx*", SearchOption.TopDirectoryOnly)
                .OrderBy(d => Path.GetFileName(d), StringComparer.OrdinalIgnoreCase);
            foreach (string d in gdxDirs)
            {
                packDirs.Add((Path.GetFileName(d).ToUpperInvariant(), d));
            }
        }

        foreach (var (_, rootDir) in packDirs)
        {
            string resDir = Path.Combine(rootDir, "resources");
            ArzArcReader.ReadTextTagsFromArc(Path.Combine(resDir, "Text_EN.arc"), tagsEn);
            ArzArcReader.ReadTextTagsFromArc(Path.Combine(resDir, "Text_ZH.arc"), tagsZh);
        }

        string locDir = Path.Combine(gameDir, "localization");
        if (Directory.Exists(locDir))
        {
            foreach (string zip in Directory.EnumerateFiles(locDir, "*.zip"))
            {
                string fn = Path.GetFileName(zip).ToLowerInvariant();
                if (fn.Contains("zh") || fn.Contains("cn") || fn.Contains("chinese"))
                    ArzArcReader.ReadTextTagsFromZip(zip, tagsZh);
                else if (fn.Contains("en"))
                    ArzArcReader.ReadTextTagsFromZip(zip, tagsEn);
            }
        }

        var merged = new Dictionary<string, ArzArcReader.ArzRecordMeta>(StringComparer.Ordinal);
        foreach (var (pack, rootDir) in packDirs)
        {
            string dbDir = Path.Combine(rootDir, "database");
            if (!Directory.Exists(dbDir)) continue;
            foreach (string arzPath in Directory.EnumerateFiles(dbDir, "*.arz", SearchOption.TopDirectoryOnly)
                .OrderBy(p => Path.GetFileName(p), StringComparer.OrdinalIgnoreCase))
            {
                foreach (var rec in ArzArcReader.ReadItemAndAffixRecords(arzPath, pack))
                    merged[rec.RecordPath] = rec;
            }
        }

        var catalog = new ItemCatalog
        {
            SchemaVersion = ItemCatalog.CurrentSchemaVersion,
            GameDir = gameDir,
            BuiltAtUtc = DateTime.UtcNow,
        };

        // 合并同类前后缀：以 (kind, ItemNameTag) 为跨语言绝对稳定键（无 Tag 时退回路径）
        var affixGroups = new Dictionary<(string Kind, string StableKey), CatalogEntry>();
        var skillGroups = new Dictionary<(string Cls, string TagOrKey), CatalogEntry>();
        var masteryNameByFolder = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

        // 先收集所有专精名称，供归属技能标注所属专精
        foreach (var rec in merged.Values)
        {
            if (rec.RecordPath.StartsWith("records/skills/playerclass", StringComparison.Ordinal) &&
                rec.RecordPath.Contains("_classtraining_", StringComparison.Ordinal))
            {
                string zh = LookupTag(tagsZh, rec.ItemNameTag, rec.DescriptionTag);
                string en = LookupTag(tagsEn, rec.ItemNameTag, rec.DescriptionTag);
                string folder = ExtractPlayerClassFolder(rec.RecordPath);
                if (!string.IsNullOrEmpty(folder) && (!string.IsNullOrEmpty(zh) || !string.IsNullOrEmpty(en)))
                    masteryNameByFolder[folder] = !string.IsNullOrEmpty(zh) ? zh : en;
            }
        }

        foreach (var rec in merged.Values)
        {
            string kind = ClassifyRecord(rec);
            if (kind == "ignore") continue;

            string zh = LookupTag(tagsZh, rec.ItemNameTag, rec.DescriptionTag);
            string en = LookupTag(tagsEn, rec.ItemNameTag, rec.DescriptionTag);
            if (string.IsNullOrEmpty(zh) && string.IsNullOrEmpty(en))
                continue;

            if (kind == "mastery")
            {
                catalog.Entries.Add(new CatalogEntry
                {
                    TagKey = ItemCatalog.ToShortDbrPath(rec.RecordPath, "mastery"),
                    RecordPath = rec.RecordPath,
                    RecordPaths = new List<string> { rec.RecordPath },
                    Kind = "mastery",
                    NameZh = zh,
                    NameEn = en,
                    Classification = "专精",
                    ItemLevel = 0,
                    SourcePack = rec.SourcePack,
                });
                continue;
            }

            if (kind == "skill")
            {
                string folder = ExtractPlayerClassFolder(rec.RecordPath);
                string cls = masteryNameByFolder.TryGetValue(folder, out var mn) ? mn : "技能";
                string stableSkillKey = !string.IsNullOrEmpty(rec.ItemNameTag) ? $"{folder}:{rec.ItemNameTag}" : rec.RecordPath;
                var sKey = (cls, stableSkillKey);
                if (!skillGroups.TryGetValue(sKey, out var sg))
                {
                    sg = new CatalogEntry
                    {
                        TagKey = ItemCatalog.ToShortDbrPath(rec.RecordPath, "skill"),
                        RecordPath = rec.RecordPath,
                        RecordPaths = new List<string>(),
                        Kind = "skill",
                        NameZh = zh,
                        NameEn = en,
                        Classification = cls,
                        ItemLevel = 0,
                        SourcePack = rec.SourcePack,
                    };
                    skillGroups[sKey] = sg;
                }
                if (!sg.RecordPaths.Contains(rec.RecordPath, StringComparer.Ordinal))
                    sg.RecordPaths.Add(rec.RecordPath);
                continue;
            }

            if (kind == "base")
            {
                string styleZh = !string.IsNullOrEmpty(rec.ItemStyleTag) && tagsZh.TryGetValue(rec.ItemStyleTag, out var sz) ? sz : "";
                string styleEn = !string.IsNullOrEmpty(rec.ItemStyleTag) && tagsEn.TryGetValue(rec.ItemStyleTag, out var se) ? se : "";
                string fullZh = ComposeStyledName(styleZh, zh);
                string fullEn = ComposeStyledName(styleEn, en);

                catalog.Entries.Add(new CatalogEntry
                {
                    TagKey = ItemCatalog.ToShortDbrPath(rec.RecordPath, "base"),
                    RecordPath = rec.RecordPath,
                    RecordPaths = new List<string> { rec.RecordPath },
                    Kind = "base",
                    NameZh = fullZh,
                    NameEn = fullEn,
                    Classification = rec.Classification,
                    ItemLevel = rec.ItemLevel,
                    SourcePack = rec.SourcePack,
                });
            }
            else if (kind == "set")
            {
                catalog.Entries.Add(new CatalogEntry
                {
                    TagKey = ItemCatalog.ToShortDbrPath(rec.RecordPath, "set"),
                    RecordPath = rec.RecordPath,
                    RecordPaths = new List<string> { rec.RecordPath },
                    Kind = "set",
                    NameZh = zh,
                    NameEn = en,
                    Classification = rec.Classification,
                    ItemLevel = rec.ItemLevel,
                    SourcePack = rec.SourcePack,
                });
            }
            else if (kind == "prefix" || kind == "suffix")
            {
                string stableKey = !string.IsNullOrEmpty(rec.ItemNameTag)
                    ? rec.ItemNameTag
                    : ItemCatalog.ToShortDbrPath(rec.RecordPath, kind);
                var gKey = (kind, stableKey);
                if (!affixGroups.TryGetValue(gKey, out var group))
                {
                    group = new CatalogEntry
                    {
                        TagKey = stableKey,
                        RecordPath = rec.RecordPath,
                        RecordPaths = new List<string>(),
                        Kind = kind,
                        NameZh = zh,
                        NameEn = en,
                        Classification = rec.Classification,
                        ItemLevel = rec.ItemLevel,
                        SourcePack = rec.SourcePack,
                    };
                    affixGroups[gKey] = group;
                }
                if (!group.RecordPaths.Contains(rec.RecordPath, StringComparer.Ordinal))
                    group.RecordPaths.Add(rec.RecordPath);
                if (rec.ItemLevel > group.ItemLevel)
                    group.ItemLevel = rec.ItemLevel;
            }
        }

        foreach (var g in affixGroups.Values)
        {
            g.RecordPaths.Sort(StringComparer.Ordinal);
            g.RecordPath = g.RecordPaths[0];
            catalog.Entries.Add(g);
        }
        foreach (var sg in skillGroups.Values)
        {
            sg.RecordPaths.Sort(StringComparer.Ordinal);
            sg.RecordPath = sg.RecordPaths[0];
            sg.TagKey = ItemCatalog.ToShortDbrPath(sg.RecordPath, "skill");
            catalog.Entries.Add(sg);
        }

        // 统一按 DBR 路径排序（同一装备的不同等级段 b001a..e 与普通/神话 upgraded/ 版本紧邻排列，前后缀/套装/技能亦严格按 DBR 排序）
        catalog.Entries.Sort((a, b) =>
        {
            int c = string.Compare(a.Kind, b.Kind, StringComparison.Ordinal);
            if (c != 0) return c;
            c = string.Compare(BuildDbrSortKey(a.RecordPath), BuildDbrSortKey(b.RecordPath), StringComparison.OrdinalIgnoreCase);
            if (c != 0) return c;
            return string.Compare(a.RecordPath, b.RecordPath, StringComparison.OrdinalIgnoreCase);
        });

        catalog.EnsureIndex();
        return catalog;
    }

    private static string LookupTag(Dictionary<string, string> dict, string primary, string fallback)
    {
        if (!string.IsNullOrEmpty(primary) && dict.TryGetValue(primary, out var v1) && !string.IsNullOrWhiteSpace(v1))
            return v1;
        if (!string.IsNullOrEmpty(fallback) && dict.TryGetValue(fallback, out var v2) && !string.IsNullOrWhiteSpace(v2))
            return v2;
        return "";
    }

    private static string ComposeStyledName(string style, string name)
    {
        if (string.IsNullOrEmpty(name)) return "";
        if (string.IsNullOrEmpty(style)) return name;
        if (name.StartsWith(style, StringComparison.OrdinalIgnoreCase)) return name;
        return $"{style} {name}";
    }

    private static string ExtractPlayerClassFolder(string recPath)
    {
        // records/skills/playerclass01/cadence1.dbr -> playerclass01
        var parts = recPath.Split('/');
        return parts.Length >= 3 ? parts[2] : "";
    }

    // Game.dll 实证：全部 23 种 GAME::ItemEquipment 装备模板（护甲/首饰/武器/副手/盾牌）
    // 严格排除设计图(itemartifactformula)、任务品(questitem)、镶嵌物(itemrelic)、附魔粉(itemenchantment)、遗物(itemartifact)、药水/卷轴/笔记等非装备
    private static readonly HashSet<string> EquipmentTemplates = new(StringComparer.OrdinalIgnoreCase)
    {
        "armor_chest.tpl", "armor_feet.tpl", "armor_hands.tpl", "armor_head.tpl",
        "armor_legs.tpl", "armor_shoulders.tpl", "armor_waist.tpl",
        "jewelry_amulet.tpl", "jewelry_medal.tpl", "jewelry_ring.tpl",
        "weapon_axe.tpl", "weapon_axe2h.tpl", "weapon_dagger.tpl", "weapon_mace.tpl",
        "weapon_mace2h.tpl", "weapon_offhand.tpl", "weapon_ranged1h.tpl", "weapon_ranged2h.tpl",
        "weapon_scepter.tpl", "weapon_spear2h.tpl", "weapon_sword.tpl", "weapon_sword2h.tpl",
        "weaponarmor_shield.tpl",
    };

    private static string BuildDbrSortKey(string recordPath)
    {
        const string upg = "records/items/upgraded/";
        if (!string.IsNullOrEmpty(recordPath) &&
            recordPath.StartsWith(upg, StringComparison.OrdinalIgnoreCase))
        {
            return "records/items/" + recordPath.Substring(upg.Length);
        }
        return recordPath ?? "";
    }

    private static string ClassifyRecord(ArzArcReader.ArzRecordMeta rec)
    {
        string recPath = rec.RecordPath;
        if (recPath.StartsWith("records/skills/playerclass", StringComparison.Ordinal))
        {
            if (recPath.Contains("_classtraining_", StringComparison.Ordinal)) return "mastery";
            // 仅保留专精目录顶层玩家技能，剔除 /pets/、/old/ 等宠物实体多等级副本与内部子技能
            int slashCount = 0;
            foreach (char ch in recPath) if (ch == '/') slashCount++;
            if (slashCount != 3) return "ignore";
            if (recPath.Contains("/_classtree_", StringComparison.Ordinal) ||
                recPath.Contains("/pet_", StringComparison.Ordinal)) return "ignore";
            return "skill";
        }
        if (recPath.Contains("/lootaffixes/prefix", StringComparison.Ordinal)) return "prefix";
        if (recPath.Contains("/lootaffixes/suffix", StringComparison.Ordinal)) return "suffix";
        if (recPath.Contains("/lootsets/", StringComparison.Ordinal) ||
            recPath.Contains("/itemsets/", StringComparison.Ordinal))
        {
            if (recPath.Contains("_blank", StringComparison.Ordinal)) return "ignore";
            return "set";
        }

        // 剔除非装备杂项（宝箱、怪物专属、装饰、任务品、测试蓝图、掉落表、破损物品等）
        if (recPath.Contains("/lootaffixes/", StringComparison.Ordinal) ||
            recPath.Contains("/loottables/", StringComparison.Ordinal) ||
            recPath.Contains("/lootchests/", StringComparison.Ordinal) ||
            recPath.Contains("/enemygear/", StringComparison.Ordinal) ||
            recPath.Contains("/decoration/", StringComparison.Ordinal) ||
            recPath.Contains("/questitems/", StringComparison.Ordinal) ||
            recPath.Contains("/misc/", StringComparison.Ordinal) ||
            recPath.Contains("blueprint_test", StringComparison.Ordinal) ||
            recPath.Contains("loottabletest", StringComparison.Ordinal))
        {
            return "ignore";
        }
        if (string.Equals(rec.Classification, "Broken", StringComparison.OrdinalIgnoreCase) ||
            string.Equals(rec.Classification, "Quest", StringComparison.OrdinalIgnoreCase))
        {
            return "ignore";
        }

        // 严格按 ItemEquipment 装备模板白名单识别装备底材（自动涵盖 /gear*、/upgraded/、/faction/ 内的真实装备，自动剔除图纸/任务品/镶嵌物/附魔粉/药水/遗物）
        string tplName = Path.GetFileName(rec.TemplateName ?? "");
        if (!string.IsNullOrEmpty(tplName) && EquipmentTemplates.Contains(tplName))
        {
            return "base";
        }

        return "ignore";
    }
}
