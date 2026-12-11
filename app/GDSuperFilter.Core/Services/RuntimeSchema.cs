using System;
using System.Collections.Generic;
using System.Text.Json.Serialization;

namespace GDSuperFilter.Core.Services;

public sealed class RuntimeSchema
{
    [JsonPropertyName("schemaVersion")] public int SchemaVersion { get; set; } = 1;
    [JsonPropertyName("abiVersion")] public int AbiVersion { get; set; } = 3;
    [JsonPropertyName("game")] public RuntimeGameMeta Game { get; set; } = new();
    [JsonPropertyName("vmSpec")] public RuntimeVmSpec VmSpec { get; set; } = new();
    [JsonPropertyName("enums")] public Dictionary<string, List<RuntimeEnumOption>> Enums { get; set; } = new(StringComparer.Ordinal);
    [JsonPropertyName("properties")] public List<RuntimePropDesc> Properties { get; set; } = new();
    [JsonPropertyName("standardProviders")] public List<ProviderManifest> StandardProviders { get; set; } = new();

    public IReadOnlyList<RuntimeEnumOption> GetEnum(string name) =>
        Enums.TryGetValue(name, out var list) ? list : Array.Empty<RuntimeEnumOption>();
}

public sealed class RuntimeGameMeta
{
    [JsonPropertyName("version")] public string Version { get; set; } = "";
    [JsonPropertyName("architecture")] public string Architecture { get; set; } = "x64";
    [JsonPropertyName("steamBuildId")] public long SteamBuildId { get; set; }
    [JsonPropertyName("recommendedProxy")] public string RecommendedProxy { get; set; } = "dinput8.dll";
    [JsonPropertyName("recommendedProxyMarker")] public string RecommendedProxyMarker { get; set; } = "GDSF_DINPUT8_PROXY_V1";
    [JsonPropertyName("modules")] public List<RuntimeGameModule> Modules { get; set; } = new();
}

public sealed class RuntimeGameModule
{
    [JsonPropertyName("name")] public string Name { get; set; } = "";
    [JsonPropertyName("size")] public long Size { get; set; }
    [JsonPropertyName("peTimestamp")] public uint PeTimestamp { get; set; }
    [JsonPropertyName("peTimestampHex")] public string PeTimestampHex { get; set; } = "";
}

public sealed class RuntimeVmSpec
{
    [JsonPropertyName("formatVersion")] public int FormatVersion { get; set; } = 3;
    [JsonPropertyName("vmSpecVersion")] public int VmSpecVersion { get; set; } = 3;
    [JsonPropertyName("headerSize")] public int HeaderSize { get; set; } = 96;
    [JsonPropertyName("maxStackDepth")] public int MaxStackDepth { get; set; } = 64;
    [JsonPropertyName("maxBytecodeSize")] public int MaxBytecodeSize { get; set; } = 262144;
    [JsonPropertyName("maxExtArgs")] public int MaxExtArgs { get; set; } = 8;
    [JsonPropertyName("maxAggregateItems")] public int MaxAggregateItems { get; set; } = 4096;
    [JsonPropertyName("maxTotalAggregateSteps")] public int MaxTotalAggregateSteps { get; set; } = 8192;
}

public sealed class RuntimeEnumOption
{
    [JsonPropertyName("value")] public string Value { get; set; } = "";
    [JsonPropertyName("labelZh")] public string LabelZh { get; set; } = "";
    [JsonPropertyName("labelEn")] public string LabelEn { get; set; } = "";
    [JsonPropertyName("keyword")] public string? Keyword { get; set; }
}

public sealed class RuntimePropDesc
{
    [JsonPropertyName("key")] public string Key { get; set; } = "";
    [JsonPropertyName("valueType")] public string ValueType { get; set; } = "number";
    [JsonPropertyName("binding")] public string Binding { get; set; } = "";
    [JsonPropertyName("a")] public int A { get; set; }
    [JsonPropertyName("b")] public int B { get; set; }
    [JsonPropertyName("c")] public int C { get; set; }
    [JsonPropertyName("labelZh")] public string LabelZh { get; set; } = "";
    [JsonPropertyName("labelEn")] public string LabelEn { get; set; } = "";
    [JsonPropertyName("group")] public string Group { get; set; } = "";
    [JsonPropertyName("enumRef")] public string? EnumRef { get; set; }
}
