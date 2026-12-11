using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using GDSuperFilter.Core.Compiler;
using GDSuperFilter.Core.Models;

namespace GDSuperFilter.Core.Services;

public sealed class RuntimeStateConfig
{
    [JsonPropertyName("superFilterEnabled")] public bool SuperFilterEnabled { get; set; }
    [JsonPropertyName("activeProfile")] public string ActiveProfile { get; set; } = "default";
    [JsonPropertyName("authorName")] public string AuthorName { get; set; } = "";
}

/// <summary>
/// 管理 %LOCALAPPDATA%\GDSuperFilter\ 下的配置方案 (*.gdsf)、编译产物 (*.sfbin v2) 与运行时状态 (state.json)。
/// </summary>
public sealed class ProfileStore
{
    private static readonly JsonSerializerOptions JsonOpts = new()
    {
        WriteIndented = true,
        PropertyNameCaseInsensitive = true,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
    };

    private static readonly UTF8Encoding Utf8NoBom = new(encoderShouldEmitUTF8Identifier: false);

    public string RootDir { get; }
    public string ProfilesDir => Path.Combine(RootDir, "profiles");
    public string ProvidersDir => Path.Combine(RootDir, "providers");
    public string LogsDir => Path.Combine(RootDir, "logs");
    public string StatePath => Path.Combine(RootDir, "state.json");

    public ProfileStore(string? rootDir = null)
    {
        RootDir = rootDir ?? Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter");
        Directory.CreateDirectory(ProfilesDir);
        Directory.CreateDirectory(ProvidersDir);
        Directory.CreateDirectory(LogsDir);
    }

    public List<string> ListProfileIds()
    {
        if (!Directory.Exists(ProfilesDir)) return new List<string>();
        return Directory.EnumerateFiles(ProfilesDir, "*.gdsf")
            .Select(f => Path.GetFileNameWithoutExtension(f))
            .OrderBy(x => x, StringComparer.OrdinalIgnoreCase)
            .ToList();
    }

    public FilterProfile? LoadProfile(string id, ItemCatalog? catalog = null)
    {
        string path = GetProfilePath(id);
        if (!File.Exists(path)) return null;
        string text = File.ReadAllText(path, Encoding.UTF8);
        var parsed = GdsfSyntax.ParseProfile(text, catalog, defaultId: SanitizeId(id));
        if (!parsed.Success || parsed.Value == null)
            throw new InvalidDataException($"解析方案 {id}.gdsf 失败：\n" + string.Join("\n", parsed.Errors));
        return parsed.Value;
    }

    public void SaveProfile(FilterProfile profile, ItemCatalog? catalog = null)
    {
        if (string.IsNullOrWhiteSpace(profile.Id))
            profile.Id = "default";
        profile.SortPrecisionRulesCanonical();
        string path = GetProfilePath(profile.Id);
        string tmp = path + ".tmp";
        File.WriteAllText(tmp, GdsfSyntax.FormatProfile(profile, catalog), Utf8NoBom);
        File.Move(tmp, path, overwrite: true);
    }

    /// <summary>
    /// 先执行静态类型与语义编译校验；通过后再原子保存 profiles/&lt;id&gt;.gdsf 与 profiles/&lt;id&gt;.sfbin。
    /// 避免将含类型错误的损坏规则落盘覆盖合法方案。
    /// </summary>
    public CompileResult SaveAndCompileProfile(
        FilterProfile profile,
        IEnumerable<ProviderManifest>? manifests = null,
        ItemCatalog? catalog = null)
    {
        var compiler = new RuleCompiler(manifests, catalog);
        var res = compiler.Compile(profile);
        if (res.Success && res.Bytecode != null)
        {
            SaveProfile(profile, catalog);
            string binPath = GetProfileSfbinPath(profile.Id);
            string tmp = binPath + ".tmp";
            File.WriteAllBytes(tmp, res.Bytecode);
            File.Move(tmp, binPath, overwrite: true);
        }
        return res;
    }

    public RuntimeStateConfig LoadState()
    {
        if (!File.Exists(StatePath)) return new RuntimeStateConfig();
        try
        {
            return JsonSerializer.Deserialize<RuntimeStateConfig>(File.ReadAllText(StatePath), JsonOpts)
                ?? new RuntimeStateConfig();
        }
        catch
        {
            return new RuntimeStateConfig();
        }
    }

    public void SaveState(RuntimeStateConfig state)
    {
        string tmp = StatePath + ".tmp";
        File.WriteAllText(tmp, JsonSerializer.Serialize(state, JsonOpts), Utf8NoBom);
        File.Move(tmp, StatePath, overwrite: true);
    }

    public string GetProfilePath(string id) => Path.Combine(ProfilesDir, SanitizeId(id) + ".gdsf");
    public string GetProfileSfbinPath(string id) => Path.Combine(ProfilesDir, SanitizeId(id) + ".sfbin");

    private static string SanitizeId(string id)
    {
        foreach (char c in Path.GetInvalidFileNameChars())
            id = id.Replace(c, '_');
        return string.IsNullOrWhiteSpace(id) ? "default" : id.Trim();
    }
}
