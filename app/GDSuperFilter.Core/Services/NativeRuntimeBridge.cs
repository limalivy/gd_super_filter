using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using GDSuperFilter.Core.Compiler;
using GDSuperFilter.Core.Models;

namespace GDSuperFilter.Core.Services;

/// <summary>
/// 与原生运行库 GDSuperFilter.dll 的无状态安全桥接层：
/// 1. 优先从本机部署的 GDSuperFilter.dll 读取权威 Schema JSON（游戏版本指纹、全部属性、枚举、动作、推荐代理与标准契约）；
/// 2. 透传调用 DLL 内的纯 C++17 .gdsf 解析器、格式化器、静态类型检查器、.sfbin 编译器、Verifier、VM 模拟器、Provider 自省与游戏目录诊断；
/// 3. 桌面端不再包含任何游戏版本常量、字节码格式定义或第二套编译器，实现游戏更新时仅替换 GDSuperFilter.dll 即可热更新。
/// </summary>
public static class NativeRuntimeBridge
{
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate IntPtr GetSchemaJsonDelegate(out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int IsGameAttachedDelegate();

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int InspectProviderDllJsonDelegate(
        [MarshalAs(UnmanagedType.LPWStr)] string dllPath,
        byte[]? outBuf,
        uint bufSize,
        out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int VerifySfbinDelegate(
        byte[] data,
        uint size,
        byte[] errBuf,
        uint errBufSize);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int SimulateSfbinDelegate(
        byte[] sfbin,
        uint sfbinSize,
        byte[] simItemJsonUtf8,
        byte[]? outResultJson,
        uint outBufSize,
        out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int ParseProfileJsonDelegate(
        byte[] gdsfUtf8,
        byte[]? catalogMapJsonUtf8,
        byte[] defaultIdUtf8,
        byte[]? outJson,
        uint bufSize,
        out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int ParseRulesJsonDelegate(
        byte[] gdsfUtf8,
        byte[]? catalogMapJsonUtf8,
        byte[]? outJson,
        uint bufSize,
        out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int FormatGdsfDelegate(
        byte[] astJsonUtf8,
        byte[]? catalogMapJsonUtf8,
        byte[]? outGdsf,
        uint bufSize,
        out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int CheckRuleJsonDelegate(
        byte[] ruleAstJsonUtf8,
        byte[]? providersJsonUtf8,
        byte[]? outJson,
        uint bufSize,
        out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int CompileDelegate(
        byte[] inputUtf8,
        byte[]? catalogMapJsonUtf8,
        byte[]? providersJsonUtf8,
        byte[]? outSfbin,
        uint sfbinBufSize,
        out uint outSfbinLen,
        byte[]? outDiagJson,
        uint diagBufSize,
        out uint outDiagLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int InspectGameDirJsonDelegate(
        [MarshalAs(UnmanagedType.LPWStr)] string gameDir,
        [MarshalAs(UnmanagedType.LPWStr)] string dataRoot,
        byte[]? outJson,
        uint bufSize,
        out uint outLen);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int SetCatalogMapJsonDelegate(byte[]? catalogMapJsonUtf8);

    private static readonly object SyncLock = new();
    private static readonly object PerfLogLock = new();
    private static readonly string PerfLogPath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "GDSuperFilter", "logs", "app.log");

    internal static void LogBridgePerf(string msg)
    {
        try
        {
            lock (PerfLogLock)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(PerfLogPath)!);
                File.AppendAllText(PerfLogPath, $"[{DateTime.Now:HH:mm:ss.fff}] [bridge-perf] {msg}\r\n");
            }
        }
        catch { }
    }
    private static readonly JsonSerializerOptions JsonOpts = new()
    {
        PropertyNameCaseInsensitive = true,
        ReadCommentHandling = JsonCommentHandling.Skip,
        AllowTrailingCommas = true,
    };

    private static readonly JsonSerializerOptions SerializeOpts = new()
    {
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
    };

    private static bool _initialized;
    private static IntPtr _dllHandle;
    private static GetSchemaJsonDelegate? _getSchemaJson;
    private static IsGameAttachedDelegate? _isGameAttached;
    private static InspectProviderDllJsonDelegate? _inspectProviderDll;
    private static VerifySfbinDelegate? _verifySfbin;
    private static SimulateSfbinDelegate? _simulateSfbin;
    private static ParseProfileJsonDelegate? _parseProfileJson;
    private static ParseRulesJsonDelegate? _parseRulesJson;
    private static FormatGdsfDelegate? _formatProfileGdsf;
    private static FormatGdsfDelegate? _formatRuleGdsf;
    private static CheckRuleJsonDelegate? _checkRuleJson;
    private static CompileDelegate? _compileProfileJson;
    private static CompileDelegate? _compileGdsfText;
    private static InspectGameDirJsonDelegate? _inspectGameDirJson;
    private static SetCatalogMapJsonDelegate? _setCatalogMapJson;

    private static readonly object CatalogSyncLock = new();
    private static readonly byte[] CachedCatalogSentinelUtf8 = Encoding.UTF8.GetBytes("@cached\0");
    private static ItemCatalog? _syncedCatalogRef;
    private static int _syncedCatalogEntryCount = -1;
    private static IntPtr _syncedCatalogDllHandle;

    private static RuntimeSchema _schema = new();
    private static string _schemaRawJson = "{}";

    public static bool IsFromLiveDll { get; private set; }
    public static string? LoadedDllPath { get; private set; }
    public static string LoadStatusMessage { get; private set; } = "";

    public static RuntimeSchema CurrentSchema
    {
        get
        {
            EnsureInitialized();
            return _schema;
        }
    }

    public static string CurrentSchemaRawJson
    {
        get
        {
            EnsureInitialized();
            return _schemaRawJson;
        }
    }

    private static void EnsureInitialized()
    {
        if (_initialized) return;
        lock (SyncLock)
        {
            if (!_initialized)
                ReloadLocked(null);
        }
    }

    public static void Reload(string? explicitDllPath = null)
    {
        lock (SyncLock)
        {
            ReloadLocked(explicitDllPath);
        }
        StatRegistry.RefreshFromSchema(_schema);
        StatCatalog.RefreshFromSchema(_schema);
    }

    /// <summary>
    /// 安全热替换已加载的 GDSuperFilter.dll（先卸载文件句柄避免 Windows 共享冲突，再拷贝并重新加载 Schema 与编译引擎）。
    /// </summary>
    public static void ReplaceAndReloadRuntimeDll(string sourceDllPath, string targetDllPath)
    {
        if (string.IsNullOrWhiteSpace(sourceDllPath) || !File.Exists(sourceDllPath))
            throw new FileNotFoundException("找不到源运行库文件", sourceDllPath);

        string srcFull = Path.GetFullPath(sourceDllPath);
        string dstFull = Path.GetFullPath(targetDllPath);

        lock (SyncLock)
        {
            if (_dllHandle != IntPtr.Zero &&
                LoadedDllPath != null &&
                string.Equals(Path.GetFullPath(LoadedDllPath), dstFull, StringComparison.OrdinalIgnoreCase))
            {
                UnloadHandleLocked();
            }

            if (!string.Equals(srcFull, dstFull, StringComparison.OrdinalIgnoreCase))
            {
                Directory.CreateDirectory(Path.GetDirectoryName(dstFull)!);
                File.Copy(srcFull, dstFull, overwrite: true);
            }

            ReloadLocked(dstFull);
        }

        StatRegistry.RefreshFromSchema(_schema);
        StatCatalog.RefreshFromSchema(_schema);
    }

    private static void UnloadHandleLocked()
    {
        if (_dllHandle != IntPtr.Zero)
        {
            NativeLibrary.Free(_dllHandle);
            _dllHandle = IntPtr.Zero;
        }
        LoadedDllPath = null;
        _getSchemaJson = null;
        _isGameAttached = null;
        _inspectProviderDll = null;
        _verifySfbin = null;
        _simulateSfbin = null;
        _parseProfileJson = null;
        _parseRulesJson = null;
        _formatProfileGdsf = null;
        _formatRuleGdsf = null;
        _checkRuleJson = null;
        _compileProfileJson = null;
        _compileGdsfText = null;
        _inspectGameDirJson = null;
        _setCatalogMapJson = null;
        lock (CatalogSyncLock)
        {
            _syncedCatalogRef = null;
            _syncedCatalogEntryCount = -1;
            _syncedCatalogDllHandle = IntPtr.Zero;
        }
    }

    private static void ReloadLocked(string? explicitDllPath)
    {
        _initialized = true;
        string? lastErr = null;
        bool foundAny = false;
        foreach (string dllPath in EnumerateRuntimeDllCandidates(explicitDllPath))
        {
            foundAny = true;
            if (TryLoadFromLiveDll(dllPath, out string? liveJson, out string? err))
            {
                var parsed = JsonSerializer.Deserialize<RuntimeSchema>(liveJson!, JsonOpts);
                if (parsed != null && parsed.Properties.Count > 0)
                {
                    _schema = parsed;
                    _schemaRawJson = liveJson!;
                    IsFromLiveDll = true;
                    LoadedDllPath = dllPath;
                    LoadStatusMessage = $"已连接运行库 GDSuperFilter.dll（适配 Grim Dawn v{parsed.Game.Version}，{parsed.Properties.Count} 项权威属性）";
                    return;
                }
                lastErr = "DLL 返回的 Schema JSON 缺少属性定义";
            }
            else
            {
                lastErr = err;
            }
        }

        if (!foundAny)
            lastErr = "未检测到已部署的 GDSuperFilter.dll";

        UnloadHandleLocked();
        string fallbackJson = LoadEmbeddedFallbackSchemaJson();
        _schema = JsonSerializer.Deserialize<RuntimeSchema>(fallbackJson, JsonOpts) ?? new RuntimeSchema();
        _schemaRawJson = fallbackJson;
        IsFromLiveDll = false;
        LoadedDllPath = null;
        LoadStatusMessage = $"⚠ {lastErr}，当前使用内置只读快照（v{_schema.Game.Version}），请先部署或导入最新 GDSuperFilter.dll";
    }

    public static string? LocateRuntimeDll(string? explicitDllPath = null)
    {
        foreach (string p in EnumerateRuntimeDllCandidates(explicitDllPath))
            return p;
        return null;
    }

    private static IEnumerable<string> EnumerateRuntimeDllCandidates(string? explicitDllPath = null)
    {
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        IEnumerable<string?> raw()
        {
            yield return explicitDllPath;
            yield return Environment.GetEnvironmentVariable("GDSF_DLL");
            yield return Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "GDSuperFilter", "GDSuperFilter.dll");
            yield return Path.Combine(AppContext.BaseDirectory, "GDSuperFilter.dll");
            yield return Path.Combine(AppContext.BaseDirectory, "native", "GDSuperFilter.dll");

            string? dir = AppContext.BaseDirectory;
            for (int i = 0; i < 8 && !string.IsNullOrEmpty(dir); i++)
            {
                yield return Path.Combine(dir, "build", "GDSuperFilter.dll");
                dir = Directory.GetParent(dir)?.FullName;
            }
        }

        foreach (string? candidate in raw())
        {
            if (string.IsNullOrWhiteSpace(candidate) || !File.Exists(candidate)) continue;
            string full = Path.GetFullPath(candidate);
            if (seen.Add(full))
                yield return full;
        }
    }

    private static bool TryLoadFromLiveDll(string dllPath, out string? schemaJson, out string? error)
    {
        schemaJson = null;
        error = null;
        try
        {
            if (_dllHandle != IntPtr.Zero &&
                LoadedDllPath != null &&
                string.Equals(Path.GetFullPath(LoadedDllPath), Path.GetFullPath(dllPath), StringComparison.OrdinalIgnoreCase) &&
                _getSchemaJson != null &&
                _compileProfileJson != null)
            {
                IntPtr p0 = _getSchemaJson(out uint len0);
                if (p0 != IntPtr.Zero && len0 > 0)
                {
                    schemaJson = Marshal.PtrToStringUTF8(p0, (int)len0);
                    return !string.IsNullOrEmpty(schemaJson);
                }
            }

            UnloadHandleLocked();

            IntPtr h = NativeLibrary.Load(dllPath);
            var getSchema = GetExport<GetSchemaJsonDelegate>(h, "gdsf_get_schema_json");
            var isAttached = GetExport<IsGameAttachedDelegate>(h, "gdsf_is_game_attached");
            var compileProf = GetExport<CompileDelegate>(h, "gdsf_compile_profile_json");
            var parseProf = GetExport<ParseProfileJsonDelegate>(h, "gdsf_parse_profile_json");

            if (isAttached != null && isAttached() != 0)
            {
                NativeLibrary.Free(h);
                error = "安全拦截：GDSuperFilter.dll 在非游戏进程中意外触发了游戏接入";
                return false;
            }
            if (getSchema == null || compileProf == null || parseProf == null)
            {
                NativeLibrary.Free(h);
                error = $"运行库 {Path.GetFileName(dllPath)} 版本过旧，缺少原生编译/语法导出接口";
                return false;
            }

            IntPtr ptr = getSchema(out uint len);
            if (ptr == IntPtr.Zero || len == 0)
            {
                NativeLibrary.Free(h);
                error = "gdsf_get_schema_json 返回空数据";
                return false;
            }

            _dllHandle = h;
            _getSchemaJson = getSchema;
            _isGameAttached = isAttached;
            _inspectProviderDll = GetExport<InspectProviderDllJsonDelegate>(h, "gdsf_inspect_provider_dll_json");
            _verifySfbin = GetExport<VerifySfbinDelegate>(h, "gdsf_verify_sfbin");
            _simulateSfbin = GetExport<SimulateSfbinDelegate>(h, "gdsf_simulate_sfbin");
            _parseProfileJson = parseProf;
            _parseRulesJson = GetExport<ParseRulesJsonDelegate>(h, "gdsf_parse_rules_json");
            _formatProfileGdsf = GetExport<FormatGdsfDelegate>(h, "gdsf_format_profile_gdsf");
            _formatRuleGdsf = GetExport<FormatGdsfDelegate>(h, "gdsf_format_rule_gdsf");
            _checkRuleJson = GetExport<CheckRuleJsonDelegate>(h, "gdsf_check_rule_json");
            _compileProfileJson = compileProf;
            _compileGdsfText = GetExport<CompileDelegate>(h, "gdsf_compile_gdsf_text");
            _inspectGameDirJson = GetExport<InspectGameDirJsonDelegate>(h, "gdsf_inspect_game_dir_json");
            _setCatalogMapJson = GetExport<SetCatalogMapJsonDelegate>(h, "gdsf_set_catalog_map_json");

            schemaJson = Marshal.PtrToStringUTF8(ptr, (int)len);
            return !string.IsNullOrEmpty(schemaJson);
        }
        catch (Exception ex)
        {
            error = $"加载 GDSuperFilter.dll 失败: {ex.Message}";
            return false;
        }
    }

    private static T? GetExport<T>(IntPtr handle, string name) where T : Delegate
    {
        return NativeLibrary.TryGetExport(handle, name, out IntPtr addr)
            ? Marshal.GetDelegateForFunctionPointer<T>(addr)
            : null;
    }

    private static string LoadEmbeddedFallbackSchemaJson()
    {
        var asm = Assembly.GetExecutingAssembly();
        const string resName = "GDSuperFilter.Core.Resources.fallback_runtime_schema.json";
        using Stream? stream = asm.GetManifestResourceStream(resName);
        if (stream == null)
            throw new InvalidOperationException($"缺少内置兜底 Schema 资源: {resName}");
        using var reader = new StreamReader(stream, Encoding.UTF8);
        return reader.ReadToEnd();
    }

    private static byte[] ToUtf8Z(string? s) => Encoding.UTF8.GetBytes((s ?? "") + "\0");

    /// <summary>
    /// 将当前词典展开映射同步至 GDSuperFilter.dll 的无状态 ABI 缓存（可于后台线程预热）。
    /// 同步后所有带同一词典的解析/格式化/编译调用仅传 8 字节 "@cached" 哨兵，彻底避免每次 4MB 重解析。
    /// </summary>
    public static void SyncCatalogToDll(ItemCatalog? catalog)
    {
        EnsureInitialized();
        var setter = _setCatalogMapJson;
        if (setter == null) return;
        if (catalog == null || catalog.Entries.Count == 0)
        {
            lock (CatalogSyncLock)
            {
                if (_syncedCatalogRef != null)
                {
                    setter(null);
                    _syncedCatalogRef = null;
                    _syncedCatalogEntryCount = -1;
                    _syncedCatalogDllHandle = IntPtr.Zero;
                }
            }
            return;
        }

        lock (CatalogSyncLock)
        {
            if (ReferenceEquals(_syncedCatalogRef, catalog) &&
                _syncedCatalogEntryCount == catalog.Entries.Count &&
                _syncedCatalogDllHandle == _dllHandle)
            {
                return;
            }
            var sw = Stopwatch.StartNew();
            byte[] mapBytes = ToUtf8Z(catalog.ToExpandMapJson());
            setter(mapBytes);
            _syncedCatalogRef = catalog;
            _syncedCatalogEntryCount = catalog.Entries.Count;
            _syncedCatalogDllHandle = _dllHandle;
            LogBridgePerf($"SyncCatalogToDll entries={catalog.Entries.Count} catB={mapBytes.Length} total={sw.Elapsed.TotalMilliseconds:F2}ms");
        }
    }

    private static byte[]? CatalogToUtf8Z(ItemCatalog? catalog)
    {
        if (catalog == null || catalog.Entries.Count == 0) return null;
        if (_setCatalogMapJson != null)
        {
            SyncCatalogToDll(catalog);
            return CachedCatalogSentinelUtf8;
        }
        return ToUtf8Z(catalog.ToExpandMapJson());
    }

    private static byte[]? ProvidersToUtf8Z(IEnumerable<ProviderManifest>? providers)
    {
        if (providers == null) return null;
        var list = providers as IList<ProviderManifest> ?? providers.ToList();
        if (list.Count == 0) return null;
        return ToUtf8Z(JsonSerializer.Serialize(list, SerializeOpts));
    }

    // ==================== 1. 原生 .gdsf 解析 / 格式化 / 类型检查 / 编译 ====================

    private sealed class ParseProfileDto
    {
        [JsonPropertyName("success")] public bool Success { get; set; }
        [JsonPropertyName("value")] public FilterProfile? Value { get; set; }
        [JsonPropertyName("errors")] public List<string>? Errors { get; set; }
    }

    private sealed class ParseRulesDto
    {
        [JsonPropertyName("success")] public bool Success { get; set; }
        [JsonPropertyName("value")] public List<FilterRule>? Value { get; set; }
        [JsonPropertyName("errors")] public List<string>? Errors { get; set; }
    }

    private sealed class CheckRuleDto
    {
        [JsonPropertyName("ok")] public bool Ok { get; set; }
        [JsonPropertyName("errors")] public List<string>? Errors { get; set; }
    }

    private sealed class CompileDiagDto
    {
        [JsonPropertyName("success")] public bool Success { get; set; }
        [JsonPropertyName("enabledRuleCount")] public int EnabledRuleCount { get; set; }
        [JsonPropertyName("precisionRuleCount")] public int PrecisionRuleCount { get; set; }
        [JsonPropertyName("generalRuleCount")] public int GeneralRuleCount { get; set; }
        [JsonPropertyName("maxStackDepth")] public int MaxStackDepth { get; set; }
        [JsonPropertyName("recordSetCount")] public int RecordSetCount { get; set; }
        [JsonPropertyName("extImportCount")] public int ExtImportCount { get; set; }
        [JsonPropertyName("errors")] public List<CompileDiagnostic>? Errors { get; set; }
        [JsonPropertyName("warnings")] public List<CompileDiagnostic>? Warnings { get; set; }
    }

    public static GdsfParseResult<FilterProfile> ParseProfile(string source, ItemCatalog? catalog = null, string defaultId = "default")
    {
        EnsureInitialized();
        if (_parseProfileJson == null)
        {
            var err = new GdsfParseResult<FilterProfile>();
            err.Errors.Add("未检测到新版 GDSuperFilter.dll，无法解析 .gdsf 方案");
            return err;
        }

        var sw = Stopwatch.StartNew();
        byte[] srcBytes = ToUtf8Z(source);
        byte[]? catBytes = CatalogToUtf8Z(catalog);
        double tPrep = sw.Elapsed.TotalMilliseconds;
        byte[] idBytes = ToUtf8Z(string.IsNullOrWhiteSpace(defaultId) ? "default" : defaultId);

        // 单次乐观缓冲调用（默认 32 KB），仅在缓冲不足 (-2) 时扩容重试一次，消除常规场景双倍解析
        var buf = new byte[Math.Max(32768, srcBytes.Length * 8 + 4096)];
        int rc = _parseProfileJson(srcBytes, catBytes, idBytes, buf, (uint)buf.Length, out uint written);
        if (rc == -2 && written > 0)
        {
            buf = new byte[written + 1];
            rc = _parseProfileJson(srcBytes, catBytes, idBytes, buf, (uint)buf.Length, out written);
        }
        double tExec = sw.Elapsed.TotalMilliseconds;
        if (rc != 0)
        {
            var err = new GdsfParseResult<FilterProfile>();
            err.Errors.Add($"原生解析执行失败 (rc={rc})");
            return err;
        }

        string json = Encoding.UTF8.GetString(buf, 0, (int)written);
        var dto = JsonSerializer.Deserialize<ParseProfileDto>(json, JsonOpts);
        double tEnd = sw.Elapsed.TotalMilliseconds;
        LogBridgePerf($"ParseProfile srcB={srcBytes.Length} catB={catBytes?.Length ?? 0} outB={written} prep={tPrep:F2}ms exec={tExec - tPrep:F2}ms deser={tEnd - tExec:F2}ms total={tEnd:F2}ms");
        var res = new GdsfParseResult<FilterProfile> { Value = dto?.Success == true ? dto.Value : null };
        if (dto?.Errors != null) res.Errors.AddRange(dto.Errors);
        return res;
    }

    public static GdsfParseResult<List<FilterRule>> ParseRules(string source, ItemCatalog? catalog = null)
    {
        EnsureInitialized();
        if (_parseRulesJson == null)
        {
            var err = new GdsfParseResult<List<FilterRule>>();
            err.Errors.Add("未检测到新版 GDSuperFilter.dll，无法解析 .gdsf 规则");
            return err;
        }

        byte[] srcBytes = ToUtf8Z(source);
        byte[]? catBytes = CatalogToUtf8Z(catalog);

        var buf = new byte[Math.Max(16384, srcBytes.Length * 8 + 4096)];
        int rc = _parseRulesJson(srcBytes, catBytes, buf, (uint)buf.Length, out uint written);
        if (rc == -2 && written > 0)
        {
            buf = new byte[written + 1];
            rc = _parseRulesJson(srcBytes, catBytes, buf, (uint)buf.Length, out written);
        }
        if (rc != 0)
        {
            var err = new GdsfParseResult<List<FilterRule>>();
            err.Errors.Add($"原生规则解析执行失败 (rc={rc})");
            return err;
        }

        string json = Encoding.UTF8.GetString(buf, 0, (int)written);
        var dto = JsonSerializer.Deserialize<ParseRulesDto>(json, JsonOpts);
        var res = new GdsfParseResult<List<FilterRule>> { Value = dto?.Success == true ? dto.Value : null };
        if (dto?.Errors != null) res.Errors.AddRange(dto.Errors);
        return res;
    }

    public static string FormatProfile(FilterProfile profile, ItemCatalog? catalog = null)
    {
        if (profile == null) throw new ArgumentNullException(nameof(profile));
        EnsureInitialized();
        if (_formatProfileGdsf == null)
            throw new InvalidOperationException("未检测到新版 GDSuperFilter.dll，无法格式化 .gdsf 方案");

        byte[] astBytes = ToUtf8Z(JsonSerializer.Serialize(profile, SerializeOpts));
        byte[]? catBytes = CatalogToUtf8Z(catalog);
        var buf = new byte[Math.Max(16384, astBytes.Length + 4096)];
        int rc = _formatProfileGdsf(astBytes, catBytes, buf, (uint)buf.Length, out uint written);
        if (rc == -2 && written > 0)
        {
            buf = new byte[written + 1];
            rc = _formatProfileGdsf(astBytes, catBytes, buf, (uint)buf.Length, out written);
        }
        if (rc != 0)
            throw new InvalidOperationException($"原生格式化失败 (rc={rc})");
        return Encoding.UTF8.GetString(buf, 0, (int)written);
    }

    public static string FormatRule(FilterRule rule, ItemCatalog? catalog = null)
    {
        if (rule == null) throw new ArgumentNullException(nameof(rule));
        EnsureInitialized();
        if (_formatRuleGdsf == null)
            throw new InvalidOperationException("未检测到新版 GDSuperFilter.dll，无法格式化 .gdsf 规则");

        var sw = Stopwatch.StartNew();
        byte[] astBytes = ToUtf8Z(JsonSerializer.Serialize(rule, SerializeOpts));
        byte[]? catBytes = CatalogToUtf8Z(catalog);
        double tPrep = sw.Elapsed.TotalMilliseconds;
        var buf = new byte[Math.Max(8192, astBytes.Length + 2048)];
        int rc = _formatRuleGdsf(astBytes, catBytes, buf, (uint)buf.Length, out uint written);
        if (rc == -2 && written > 0)
        {
            buf = new byte[written + 1];
            rc = _formatRuleGdsf(astBytes, catBytes, buf, (uint)buf.Length, out written);
        }
        double tExec = sw.Elapsed.TotalMilliseconds;
        if (rc != 0)
            throw new InvalidOperationException($"原生格式化规则失败 (rc={rc})");
        LogBridgePerf($"FormatRule rule='{rule.Name}' astB={astBytes.Length} catB={catBytes?.Length ?? 0} outB={written} prep={tPrep:F2}ms exec={tExec - tPrep:F2}ms total={tExec:F2}ms");
        return Encoding.UTF8.GetString(buf, 0, (int)written);
    }

    public static void CheckRule(FilterRule rule, IEnumerable<ProviderManifest>? providers, Action<string> addError)
    {
        if (rule == null) return;
        EnsureInitialized();
        if (_checkRuleJson == null)
        {
            addError("未检测到新版 GDSuperFilter.dll，无法执行静态类型检查");
            return;
        }

        var sw = Stopwatch.StartNew();
        byte[] ruleBytes = ToUtf8Z(JsonSerializer.Serialize(rule, SerializeOpts));
        byte[]? provBytes = ProvidersToUtf8Z(providers);
        double tPrep = sw.Elapsed.TotalMilliseconds;
        var buf = new byte[8192];
        int rc = _checkRuleJson(ruleBytes, provBytes, buf, (uint)buf.Length, out uint written);
        if (rc == -2 && written > 0)
        {
            buf = new byte[written + 1];
            rc = _checkRuleJson(ruleBytes, provBytes, buf, (uint)buf.Length, out written);
        }
        double tExec = sw.Elapsed.TotalMilliseconds;
        if (rc != 0)
        {
            addError($"原生类型检查执行失败 (rc={rc})");
            return;
        }
        string json = Encoding.UTF8.GetString(buf, 0, (int)written);
        var dto = JsonSerializer.Deserialize<CheckRuleDto>(json, JsonOpts);
        double tEnd = sw.Elapsed.TotalMilliseconds;
        LogBridgePerf($"CheckRule rule='{rule.Name}' astB={ruleBytes.Length} provB={provBytes?.Length ?? 0} prep={tPrep:F2}ms exec={tExec - tPrep:F2}ms total={tEnd:F2}ms errs={dto?.Errors?.Count ?? 0}");
        if (dto?.Errors != null)
        {
            foreach (string e in dto.Errors) addError(e);
        }
    }

    public static CompileResult CompileProfile(FilterProfile? profile, IEnumerable<ProviderManifest>? manifests = null, ItemCatalog? catalog = null)
    {
        if (profile == null)
        {
            var err = new CompileResult();
            err.Errors.Add(new CompileDiagnostic { Message = "配置方案为空" });
            return err;
        }
        EnsureInitialized();
        if (_compileProfileJson == null)
        {
            var err = new CompileResult();
            err.Errors.Add(new CompileDiagnostic { Message = "未检测到新版 GDSuperFilter.dll，无法编译 .sfbin" });
            return err;
        }

        byte[] astBytes = ToUtf8Z(JsonSerializer.Serialize(profile, SerializeOpts));
        return InvokeNativeCompile(_compileProfileJson, astBytes, catalog, manifests);
    }

    public static CompileResult CompileGdsfText(string gdsfText, IEnumerable<ProviderManifest>? manifests = null, ItemCatalog? catalog = null)
    {
        EnsureInitialized();
        if (_compileGdsfText == null)
        {
            var err = new CompileResult();
            err.Errors.Add(new CompileDiagnostic { Message = "未检测到新版 GDSuperFilter.dll，无法编译 .gdsf" });
            return err;
        }

        byte[] srcBytes = ToUtf8Z(gdsfText);
        return InvokeNativeCompile(_compileGdsfText, srcBytes, catalog, manifests);
    }

    private static CompileResult InvokeNativeCompile(
        CompileDelegate fn, byte[] inputUtf8, ItemCatalog? catalog, IEnumerable<ProviderManifest>? manifests)
    {
        var sw = Stopwatch.StartNew();
        byte[]? catBytes = CatalogToUtf8Z(catalog);
        byte[]? provBytes = ProvidersToUtf8Z(manifests);
        double tPrep = sw.Elapsed.TotalMilliseconds;

        var binBuf = new byte[65536];
        var diagBuf = new byte[16384];
        int rc = fn(inputUtf8, catBytes, provBytes,
            binBuf, (uint)binBuf.Length, out uint binWritten,
            diagBuf, (uint)diagBuf.Length, out uint diagWritten);
        if (rc == -2)
        {
            binBuf = binWritten > 0 ? new byte[binWritten] : Array.Empty<byte>();
            diagBuf = new byte[Math.Max(diagWritten + 1, 64)];
            rc = fn(inputUtf8, catBytes, provBytes,
                binBuf.Length > 0 ? binBuf : null, (uint)binBuf.Length, out binWritten,
                diagBuf, (uint)diagBuf.Length, out diagWritten);
        }
        double tExec = sw.Elapsed.TotalMilliseconds;
        LogBridgePerf($"Compile inB={inputUtf8.Length} catB={catBytes?.Length ?? 0} sfbinB={binWritten} prep={tPrep:F2}ms exec={tExec - tPrep:F2}ms total={tExec:F2}ms");
        if (rc != 0 && !(rc == 1 && binWritten == 0))
        {
            var err = new CompileResult();
            err.Errors.Add(new CompileDiagnostic { Message = $"原生编译器执行失败 (rc={rc})" });
            return err;
        }

        string diagJson = Encoding.UTF8.GetString(diagBuf, 0, (int)diagWritten);
        var dto = JsonSerializer.Deserialize<CompileDiagDto>(diagJson, JsonOpts);
        if (dto == null)
        {
            var err = new CompileResult();
            err.Errors.Add(new CompileDiagnostic { Message = "无法解析原生编译器返回的诊断 JSON" });
            return err;
        }

        byte[]? finalBin = (dto.Success && binWritten > 0 && binBuf != null)
            ? (binWritten == binBuf.Length ? binBuf : binBuf[..(int)binWritten])
            : null;

        var res = new CompileResult
        {
            Bytecode = finalBin,
            EnabledRuleCount = dto.EnabledRuleCount,
            PrecisionRuleCount = dto.PrecisionRuleCount,
            GeneralRuleCount = dto.GeneralRuleCount,
            MaxStackDepth = dto.MaxStackDepth,
            RecordSetCount = dto.RecordSetCount,
            ExtImportCount = dto.ExtImportCount,
        };
        if (dto.Errors != null) res.Errors.AddRange(dto.Errors);
        if (dto.Warnings != null) res.Warnings.AddRange(dto.Warnings);
        return res;
    }

    // ==================== 2. 游戏目录与版本指纹诊断（由 DLL 亲自完成）====================

    public static GameFingerprint? InspectGameDir(string? gameDir, string? dataRoot)
    {
        EnsureInitialized();
        if (_inspectGameDirJson == null) return null;

        string g = gameDir ?? "";
        string r = dataRoot ?? "";
        int qrc = _inspectGameDirJson(g, r, null, 0, out uint needed);
        if (qrc != 1 || needed == 0) return null;

        var buf = new byte[needed + 1];
        int rc = _inspectGameDirJson(g, r, buf, (uint)buf.Length, out uint written);
        if (rc != 0) return null;

        string json = Encoding.UTF8.GetString(buf, 0, (int)written);
        var fp = JsonSerializer.Deserialize<GameFingerprint>(json, JsonOpts);
        if (fp != null)
        {
            return new GameFingerprint
            {
                Found = fp.Found,
                GameDir = fp.GameDir,
                TargetGameVersion = fp.TargetGameVersion,
                GameDllSize = fp.GameDllSize,
                GameDllTimestamp = fp.GameDllTimestamp,
                EngineDllSize = fp.EngineDllSize,
                EngineDllTimestamp = fp.EngineDllTimestamp,
                VersionMatched = fp.VersionMatched,
                ProxyInstalled = fp.ProxyInstalled,
                ProxyFileName = fp.ProxyFileName,
                RecommendedProxy = fp.RecommendedProxy,
                RecommendedProxyMarker = fp.RecommendedProxyMarker,
                RuntimeDllInstalled = fp.RuntimeDllInstalled,
                GdibDetected = fp.GdibDetected,
                SchemaFromLiveDll = IsFromLiveDll,
                Summary = fp.Summary,
            };
        }
        return null;
    }

    // ==================== 3. 外部 Provider 自省 / Verifier / VM 模拟 ====================

    public static ProviderManifest? InspectProviderDll(string dllPath)
    {
        EnsureInitialized();
        if (_inspectProviderDll == null || string.IsNullOrWhiteSpace(dllPath) || !File.Exists(dllPath))
            return null;

        int qrc = _inspectProviderDll(dllPath, null, 0, out uint needed);
        if (qrc != 1 || needed == 0)
            return null;

        var buf = new byte[needed + 1];
        int rc = _inspectProviderDll(dllPath, buf, (uint)buf.Length, out uint written);
        if (rc != 0)
            return null;

        string json = Encoding.UTF8.GetString(buf, 0, (int)written);
        var manifest = ProviderScanner.ParseManifest(json, dllPath);
        if (manifest != null)
            manifest.SourceKind = "dll";
        return manifest;
    }

    public static bool VerifySfbin(byte[] sfbin, out string error)
    {
        EnsureInitialized();
        if (_verifySfbin == null)
        {
            error = "未检测到运行库 GDSuperFilter.dll，无法执行原生 Verifier 校验";
            return false;
        }
        var errBuf = new byte[1024];
        int rc = _verifySfbin(sfbin, (uint)sfbin.Length, errBuf, (uint)errBuf.Length);
        if (rc == 0)
        {
            error = "";
            return true;
        }
        int z = Array.IndexOf(errBuf, (byte)0);
        error = Encoding.UTF8.GetString(errBuf, 0, z >= 0 ? z : errBuf.Length);
        return false;
    }

    private sealed class SimResultDto
    {
        [JsonPropertyName("ok")] public bool Ok { get; set; }
        [JsonPropertyName("error")] public string? Error { get; set; }
        [JsonPropertyName("matched")] public bool Matched { get; set; }
        [JsonPropertyName("matchedRuleIndex")] public int MatchedRuleIndex { get; set; } = -1;
        [JsonPropertyName("visibility")] public int Visibility { get; set; }
        [JsonPropertyName("beam")] public int Beam { get; set; }
        [JsonPropertyName("minimap")] public int Minimap { get; set; }
        [JsonPropertyName("sound")] public int Sound { get; set; }
        [JsonPropertyName("color")] public int Color { get; set; }
        [JsonPropertyName("instructionsExecuted")] public int InstructionsExecuted { get; set; }
        [JsonPropertyName("statReads")] public int StatReads { get; set; }
    }

    public static SimulationDecision SimulateSfbin(byte[] sfbin, SimulatedItem item)
    {
        EnsureInitialized();
        if (_simulateSfbin == null)
            throw new InvalidOperationException("未检测到运行库 GDSuperFilter.dll，无法运行原生 VM 模拟，请先部署运行库。");

        string itemJson = SerializeSimulatedItem(item);
        byte[] itemUtf8 = Encoding.UTF8.GetBytes(itemJson + "\0");

        int qrc = _simulateSfbin(sfbin, (uint)sfbin.Length, itemUtf8, null, 0, out uint needed);
        if (qrc != 1 || needed == 0)
            throw new InvalidOperationException($"原生 VM 模拟查询缓冲失败 (rc={qrc})");

        var outBuf = new byte[needed + 1];
        int rc = _simulateSfbin(sfbin, (uint)sfbin.Length, itemUtf8, outBuf, (uint)outBuf.Length, out uint written);
        if (rc != 0)
            throw new InvalidOperationException($"原生 VM 模拟执行失败 (rc={rc})");

        string resJson = Encoding.UTF8.GetString(outBuf, 0, (int)written);
        var dto = JsonSerializer.Deserialize<SimResultDto>(resJson, JsonOpts)
            ?? throw new InvalidDataException("原生 VM 返回了无法解析的结果 JSON");
        if (!dto.Ok)
            throw new InvalidDataException(dto.Error ?? "原生 VM 校验或执行失败");

        return new SimulationDecision
        {
            Matched = dto.Matched,
            MatchedRuleIndex = dto.MatchedRuleIndex,
            Visibility = dto.Visibility,
            Beam = dto.Beam,
            Minimap = dto.Minimap,
            Sound = dto.Sound,
            Color = dto.Color,
            InstructionsExecuted = dto.InstructionsExecuted,
            StatReads = dto.StatReads,
        };
    }

    private static Dictionary<string, object?> BuildItemPayload(SimulatedItem item, bool includeExt)
    {
        var charStats = new Dictionary<string, float>();
        foreach (var kv in item.CharStats) charStats[$"{kv.Key.attrType}:{kv.Key.mode}"] = kv.Value;

        var combatStats = new Dictionary<string, float>();
        foreach (var kv in item.CombatStats) combatStats[$"{kv.Key.domain}:{kv.Key.combatType}:{kv.Key.dmgType}"] = kv.Value;

        var skillStats = new Dictionary<string, float>();
        foreach (var kv in item.SkillStats) skillStats[$"{kv.Key.skillType}:{kv.Key.isMod}"] = kv.Value;

        var petCharStats = new Dictionary<string, float>();
        foreach (var kv in item.PetCharStats) petCharStats[$"{kv.Key.attrType}:{kv.Key.mode}"] = kv.Value;

        var petCombatStats = new Dictionary<string, float>();
        foreach (var kv in item.PetCombatStats) petCombatStats[$"{kv.Key.domain}:{kv.Key.combatType}:{kv.Key.dmgType}"] = kv.Value;

        var conversions = new Dictionary<string, float>();
        foreach (var kv in item.Conversions) conversions[$"{kv.Key.scope}:{kv.Key.fromType}:{kv.Key.toType}"] = kv.Value;

        var racialDamage = new Dictionary<string, float>();
        foreach (var kv in item.RacialDamage) racialDamage[kv.Key.ToString()] = kv.Value;

        var payload = new Dictionary<string, object?>
        {
            ["classification"] = item.Classification,
            ["dropClassification"] = item.DropClassification,
            ["itemType"] = item.ItemType,
            ["weaponType"] = item.WeaponType,
            ["itemLevel"] = item.ItemLevel,
            ["reqLevel"] = item.ReqLevel,
            ["flags"] = item.Flags,
            ["baseRecord"] = item.BaseRecord,
            ["prefixRecord"] = item.PrefixRecord,
            ["suffixRecord"] = item.SuffixRecord,
            ["setRecord"] = item.SetRecord,
            ["ascendantRecord"] = item.AscendantRecord,
            ["charStats"] = charStats,
            ["combatStats"] = combatStats,
            ["skillStats"] = skillStats,
            ["shieldStats"] = item.ShieldStats,
            ["petCharStats"] = petCharStats,
            ["petCombatStats"] = petCombatStats,
            ["conversions"] = conversions,
            ["racialDamage"] = racialDamage,
            ["propStats"] = item.PropStats,
            ["allSkillAugment"] = item.AllSkillAugment,
            ["masteryAugments"] = item.MasteryAugments,
            ["skillAugments"] = item.SkillAugments,
            ["skillModifiers"] = item.SkillModifiers,
            ["mockDynamicProps"] = item.MockDynamicProps,
        };

        if (includeExt)
        {
            payload["readyProviders"] = item.ReadyProviders;
            payload["mockExtValues"] = item.MockExtValues;

            var cols = new Dictionary<string, List<Dictionary<string, object?>>>();
            foreach (var kv in item.MockExtCollections)
            {
                var list = new List<Dictionary<string, object?>>(kv.Value.Count);
                foreach (var elem in kv.Value)
                    list.Add(BuildItemPayload(elem, includeExt: false));
                cols[kv.Key] = list;
            }
            payload["mockExtCollections"] = cols;
        }
        return payload;
    }

    private static string SerializeSimulatedItem(SimulatedItem item) =>
        JsonSerializer.Serialize(BuildItemPayload(item, includeExt: true));
}
