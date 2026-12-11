using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace GDSuperFilter.Core.Services;

public sealed class ProviderManifest
{
    [JsonPropertyName("schemaVersion")] public int SchemaVersion { get; set; } = 3;
    [JsonPropertyName("abiVersion")] public int AbiVersion { get; set; } = 3;
    [JsonPropertyName("providerId")] public string ProviderId { get; set; } = "";
    [JsonPropertyName("displayName")] public string DisplayName { get; set; } = "";
    [JsonPropertyName("version")] public string Version { get; set; } = "";
    [JsonPropertyName("description")] public string Description { get; set; } = "";
    [JsonPropertyName("functions")] public List<ProviderFunctionSpec> Functions { get; set; } = new();
    [JsonIgnore] public string SourceFile { get; set; } = "";
    /// <summary>dll | runtime_snapshot | mock_json</summary>
    [JsonIgnore] public string SourceKind { get; set; } = "mock_json";
}

public sealed class ProviderFunctionSpec
{
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("displayName")] public string DisplayName { get; set; } = "";
    [JsonPropertyName("description")] public string Description { get; set; } = "";
    [JsonPropertyName("returnType")] public string ReturnType { get; set; } = "int32"; // bool|int32|float32|number|string|collection
    [JsonPropertyName("args")] public List<ProviderArgSpec> Args { get; set; } = new();
    [JsonPropertyName("blockly")] public ProviderBlocklySpec? Blockly { get; set; }
}

public sealed class ProviderArgSpec
{
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("displayName")] public string DisplayName { get; set; } = "";
    [JsonPropertyName("type")] public string Type { get; set; } = "int32"; // bool|int32|float32|number|string
    [JsonPropertyName("default")] public JsonElement? Default { get; set; }
    [JsonPropertyName("options")] public List<ProviderArgOption>? Options { get; set; }
}

public sealed class ProviderArgOption
{
    [JsonPropertyName("label")] public string Label { get; set; } = "";
    [JsonPropertyName("value")] public JsonElement Value { get; set; }
}

public sealed class ProviderBlocklySpec
{
    [JsonPropertyName("category")] public string Category { get; set; } = "";
    [JsonPropertyName("colour")] public int Colour { get; set; } = 285;
    [JsonPropertyName("message")] public string Message { get; set; } = "";
    [JsonPropertyName("tooltip")] public string Tooltip { get; set; } = "";
}

/// <summary>
/// 统一外部 Provider 发现器（按优先级去重）：
/// 1. 自描述外部 DLL：直接扫描 %LOCALAPPDATA%\GDSuperFilter\providers\*.dll 并通过 GDSuperFilter.dll 调用 gdsf_export_provider；
/// 2. 运行期快照：读取游戏内 GDSuperFilter.dll 自动落盘的 %LOCALAPPDATA%\GDSuperFilter\providers_snapshot.json（覆盖 Push 注册的外部工具）；
/// 3. 离线开发 Mock：读取 providers\*.mock.json / *.provider.json，便于无 DLL 时开发调试与模拟。
/// </summary>
public static class ProviderScanner
{
    private static readonly JsonSerializerOptions JsonOpts = new()
    {
        PropertyNameCaseInsensitive = true,
        ReadCommentHandling = JsonCommentHandling.Skip,
        AllowTrailingCommas = true,
    };

    public static string GetDefaultProvidersDir() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter", "providers");

    public static List<ProviderManifest> ScanDirectory(string? providersDir = null, string? snapshotFile = null)
    {
        string dir = providersDir ?? GetDefaultProvidersDir();
        string snap = snapshotFile ?? Path.Combine(
            Directory.GetParent(dir)?.FullName ?? Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "GDSuperFilter"),
            "providers_snapshot.json");

        var byId = new Dictionary<string, ProviderManifest>(StringComparer.OrdinalIgnoreCase);

        // 优先级 0：GDSuperFilter.dll 权威 Schema 内置定义的标准外部能力契约（如 "stash" 外部仓库契约）
        // Blockly 与编译器只依赖 GDSuperFilter.dll 定义的契约，彻底解耦具体仓库工具（GDIB / 第三方仓库即插即用）
        foreach (var stdRaw in NativeRuntimeBridge.CurrentSchema.StandardProviders)
        {
            var stdCopy = new ProviderManifest
            {
                SchemaVersion = stdRaw.SchemaVersion,
                AbiVersion = stdRaw.AbiVersion,
                ProviderId = stdRaw.ProviderId,
                DisplayName = stdRaw.DisplayName,
                Version = stdRaw.Version,
                Description = stdRaw.Description,
                Functions = new List<ProviderFunctionSpec>(stdRaw.Functions),
            };
            var norm = NormalizeManifest(stdCopy, "GDSuperFilter.dll (标准契约)", "schema_contract");
            if (norm != null)
                byId[norm.ProviderId] = norm;
        }

        // 优先级 1：自描述扩展插件 providers\*.dll（供非标准第三方扩展使用，或覆盖展示信息）
        if (Directory.Exists(dir))
        {
            foreach (string dll in Directory.EnumerateFiles(dir, "*.dll", SearchOption.TopDirectoryOnly))
            {
                try
                {
                    var m = NativeRuntimeBridge.InspectProviderDll(dll);
                    if (m != null && !byId.ContainsKey(m.ProviderId))
                        byId[m.ProviderId] = m;
                }
                catch { }
            }
        }

        // 优先级 2：读取游戏运行时落盘的 Push/Pull 聚合快照（仅补充非标准扩展，不破坏标准契约元数据）
        if (File.Exists(snap))
        {
            try
            {
                string json = File.ReadAllText(snap);
                var list = JsonSerializer.Deserialize<List<ProviderManifest>>(json, JsonOpts);
                if (list != null)
                {
                    foreach (var raw in list)
                    {
                        var norm = NormalizeManifest(raw, snap, "runtime_snapshot");
                        if (norm == null) continue;
                        if (!byId.ContainsKey(norm.ProviderId))
                            byId[norm.ProviderId] = norm;
                        else if (byId[norm.ProviderId].SourceKind == "schema_contract" &&
                                 !string.IsNullOrWhiteSpace(norm.DisplayName))
                        {
                            // 保持标准契约函数签名，仅在展示名中提示当前游戏内实机接入的实现（如 GDIB 装备盒）
                            byId[norm.ProviderId].Description =
                                $"{byId[norm.ProviderId].Description} [当前运行期实现: {norm.DisplayName} v{norm.Version}]";
                        }
                    }
                }
            }
            catch { }
        }

        // 优先级 3：离线开发调试 Mock 清单（*.mock.json 与 *.provider.json）
        if (Directory.Exists(dir))
        {
            var mockFiles = new List<string>();
            mockFiles.AddRange(Directory.EnumerateFiles(dir, "*.mock.json", SearchOption.TopDirectoryOnly));
            mockFiles.AddRange(Directory.EnumerateFiles(dir, "*.provider.json", SearchOption.TopDirectoryOnly));
            foreach (string file in mockFiles)
            {
                try
                {
                    var m = ParseManifest(File.ReadAllText(file), file);
                    if (m != null && !byId.ContainsKey(m.ProviderId))
                    {
                        m.SourceKind = "mock_json";
                        byId[m.ProviderId] = m;
                    }
                }
                catch { }
            }
        }

        var result = new List<ProviderManifest>(byId.Values);
        result.Sort((a, b) => string.Compare(a.ProviderId, b.ProviderId, StringComparison.OrdinalIgnoreCase));
        return result;
    }

    public static ProviderManifest? ParseManifest(string json, string sourceFile = "")
    {
        var manifest = JsonSerializer.Deserialize<ProviderManifest>(json, JsonOpts);
        return NormalizeManifest(manifest, sourceFile, "mock_json");
    }

    private static ProviderManifest? NormalizeManifest(ProviderManifest? manifest, string sourceFile, string sourceKind)
    {
        if (manifest == null || (manifest.SchemaVersion != 1 && manifest.SchemaVersion != 3) ||
            string.IsNullOrWhiteSpace(manifest.ProviderId))
            return null;

        manifest.SourceFile = sourceFile;
        manifest.SourceKind = sourceKind;
        manifest.ProviderId = manifest.ProviderId.Trim();
        if (string.IsNullOrWhiteSpace(manifest.DisplayName))
            manifest.DisplayName = manifest.ProviderId;

        manifest.Functions.RemoveAll(f => string.IsNullOrWhiteSpace(f.Name) || f.Args.Count > 8);
        return manifest;
    }

    public static byte MapTypeNameToAbiByte(string typeName) => typeName.Trim().ToLowerInvariant() switch
    {
        "bool" => 1,
        "int" or "int32" or "i32" => 2,
        "float" or "float32" or "f32" => 3,
        "string" or "str" => 4,
        "float64" or "double" or "f64" or "number" => 5,
        "collection" => 6,
        _ => 5,
    };
}
