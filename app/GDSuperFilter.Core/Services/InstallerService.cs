using System;
using System.Buffers.Binary;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json.Serialization;

namespace GDSuperFilter.Core.Services;

public sealed class GameFingerprint
{
    [JsonPropertyName("found")] public bool Found { get; init; }
    [JsonPropertyName("gameDir")] public string GameDir { get; init; } = "";
    [JsonPropertyName("targetGameVersion")] public string TargetGameVersion { get; init; } = "";
    [JsonPropertyName("gameDllSize")] public long GameDllSize { get; init; }
    [JsonPropertyName("gameDllTimestamp")] public uint GameDllTimestamp { get; init; }
    [JsonPropertyName("engineDllSize")] public long EngineDllSize { get; init; }
    [JsonPropertyName("engineDllTimestamp")] public uint EngineDllTimestamp { get; init; }
    [JsonPropertyName("versionMatched")] public bool VersionMatched { get; init; }
    [JsonPropertyName("proxyInstalled")] public bool ProxyInstalled { get; init; }
    [JsonPropertyName("proxyFileName")] public string ProxyFileName { get; init; } = "dinput8.dll";
    [JsonPropertyName("recommendedProxy")] public string RecommendedProxy { get; init; } = "dinput8.dll";
    [JsonPropertyName("recommendedProxyMarker")] public string RecommendedProxyMarker { get; init; } = "GDSF_DINPUT8_PROXY_V1";
    [JsonPropertyName("runtimeDllInstalled")] public bool RuntimeDllInstalled { get; init; }
    [JsonPropertyName("gdibDetected")] public bool GdibDetected { get; init; }
    [JsonPropertyName("schemaFromLiveDll")] public bool SchemaFromLiveDll { get; init; }
    [JsonPropertyName("summary")] public string Summary { get; init; } = "";
}

/// <summary>
/// 检测 Grim Dawn 安装目录、透传 GDSuperFilter.dll 完成权威模块指纹诊断，
/// 并基于 DLL 声明的 recommendedProxy / recommendedProxyMarker 安全安装、卸载与热更新运行库。
/// 桌面端不再硬编码任何游戏版本指纹或绑定单一代理文件名。
/// </summary>
public static class InstallerService
{
    public static string GetRecommendedProxyFileName()
    {
        string p = NativeRuntimeBridge.CurrentSchema.Game.RecommendedProxy;
        return string.IsNullOrWhiteSpace(p) ? "dinput8.dll" : p.Trim();
    }

    public static string GetRecommendedProxyMarker()
    {
        string m = NativeRuntimeBridge.CurrentSchema.Game.RecommendedProxyMarker;
        return string.IsNullOrWhiteSpace(m) ? "GDSF_DINPUT8_PROXY_V1" : m.Trim();
    }

    public static string? AutoDetectGameDir()
    {
        string[] candidates =
        {
            @"C:\Program Files (x86)\Steam\steamapps\common\Grim Dawn",
            @"C:\Program Files\Steam\steamapps\common\Grim Dawn",
            @"D:\SteamLibrary\steamapps\common\Grim Dawn",
            @"E:\SteamLibrary\steamapps\common\Grim Dawn",
            @"F:\SteamLibrary\steamapps\common\Grim Dawn",
            @"G:\SteamLibrary\steamapps\common\Grim Dawn",
        };
        foreach (string c in candidates)
        {
            if (File.Exists(Path.Combine(c, "x64", "Game.dll")) &&
                File.Exists(Path.Combine(c, "x64", "Engine.dll")))
                return c;
        }
        return null;
    }

    public static GameFingerprint Inspect(string? gameDir, string? dataRoot = null)
    {
        string root = dataRoot ?? Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter");

        // 优先直接透传调用 GDSuperFilter.dll 导出的权威诊断接口
        var nativeFp = NativeRuntimeBridge.InspectGameDir(gameDir, root);
        if (nativeFp != null)
            return nativeFp;

        // 降级：尚未部署运行库 DLL 时，仅使用只读兜底快照做基础诊断
        bool runtimeInstalled = File.Exists(Path.Combine(root, "GDSuperFilter.dll"));
        var schema = NativeRuntimeBridge.CurrentSchema;
        var gameMeta = schema.Game;
        string targetVer = string.IsNullOrWhiteSpace(gameMeta.Version) ? "unknown" : gameMeta.Version;
        string recProxy = GetRecommendedProxyFileName();
        string recMarker = GetRecommendedProxyMarker();

        if (string.IsNullOrWhiteSpace(gameDir) || !Directory.Exists(gameDir))
        {
            return new GameFingerprint
            {
                Found = false,
                TargetGameVersion = targetVer,
                ProxyFileName = recProxy,
                RecommendedProxy = recProxy,
                RecommendedProxyMarker = recMarker,
                RuntimeDllInstalled = runtimeInstalled,
                SchemaFromLiveDll = NativeRuntimeBridge.IsFromLiveDll,
                Summary = "未检测到 Grim Dawn 安装目录",
            };
        }

        string gameDll = Path.Combine(gameDir, "x64", "Game.dll");
        string engineDll = Path.Combine(gameDir, "x64", "Engine.dll");
        if (!File.Exists(gameDll) || !File.Exists(engineDll))
        {
            return new GameFingerprint
            {
                Found = false,
                GameDir = gameDir,
                TargetGameVersion = targetVer,
                ProxyFileName = recProxy,
                RecommendedProxy = recProxy,
                RecommendedProxyMarker = recMarker,
                RuntimeDllInstalled = runtimeInstalled,
                SchemaFromLiveDll = NativeRuntimeBridge.IsFromLiveDll,
                Summary = "目录下缺少 x64/Game.dll 或 x64/Engine.dll",
            };
        }

        var gInfo = new FileInfo(gameDll);
        var eInfo = new FileInfo(engineDll);
        uint gTs = ReadPeTimestamp(gameDll);
        uint eTs = ReadPeTimestamp(engineDll);

        var expGame = gameMeta.Modules.FirstOrDefault(m => m.Name.Equals("Game.dll", StringComparison.OrdinalIgnoreCase));
        var expEngine = gameMeta.Modules.FirstOrDefault(m => m.Name.Equals("Engine.dll", StringComparison.OrdinalIgnoreCase));
        bool matched = expGame != null && expEngine != null &&
                       gInfo.Length == expGame.Size &&
                       gTs == expGame.PeTimestamp &&
                       eInfo.Length == expEngine.Size &&
                       eTs == expEngine.PeTimestamp;

        string winmmPath = Path.Combine(gameDir, "x64", "winmm.dll");
        string recProxyPath = Path.Combine(gameDir, "x64", recProxy);
        bool proxyInstalled = File.Exists(recProxyPath) && ContainsAsciiMarker(recProxyPath, recMarker);
        string proxyFileName = recProxy;

        string gdibDll = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDIB", "GDIB.dll");
        bool gdibDetected = File.Exists(gdibDll) ||
                            (File.Exists(winmmPath) && ContainsAsciiMarker(winmmPath, "GDIB_WINMM_PROXY_V1"));

        string summary = matched
            ? $"已匹配 Grim Dawn v{targetVer} ({gameMeta.Architecture}) 官方模块指纹 [来源: 内置快照]"
            : $"模块指纹与当前适配的 v{targetVer} 不一致 (Game.dll={gInfo.Length}/0x{gTs:X8}, Engine.dll={eInfo.Length}/0x{eTs:X8})，请导入新版 GDSuperFilter.dll";

        return new GameFingerprint
        {
            Found = true,
            GameDir = gameDir,
            TargetGameVersion = targetVer,
            GameDllSize = gInfo.Length,
            GameDllTimestamp = gTs,
            EngineDllSize = eInfo.Length,
            EngineDllTimestamp = eTs,
            VersionMatched = matched,
            ProxyInstalled = proxyInstalled,
            ProxyFileName = proxyFileName,
            RecommendedProxy = recProxy,
            RecommendedProxyMarker = recMarker,
            RuntimeDllInstalled = runtimeInstalled,
            GdibDetected = gdibDetected,
            SchemaFromLiveDll = NativeRuntimeBridge.IsFromLiveDll,
            Summary = summary,
        };
    }

    /// <summary>
    /// 仅热更新运行库 GDSuperFilter.dll（无需重新安装或升级桌面端）。
    /// 游戏版本更新时，用户只需导入新版 GDSuperFilter.dll，即可自动刷新游戏指纹、属性、枚举与内置编译器。
    /// </summary>
    public static (bool Ok, string Message) ImportRuntimeDll(string sourceRuntimeDll, string? dataRoot = null)
    {
        if (string.IsNullOrWhiteSpace(sourceRuntimeDll) || !File.Exists(sourceRuntimeDll))
            return (false, $"找不到运行库文件: {sourceRuntimeDll}");

        string root = dataRoot ?? Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter");
        string dstRuntime = Path.Combine(root, "GDSuperFilter.dll");
        try
        {
            NativeRuntimeBridge.ReplaceAndReloadRuntimeDll(sourceRuntimeDll, dstRuntime);
            if (!NativeRuntimeBridge.IsFromLiveDll)
                return (false, $"导入的 DLL 无效或版本过旧：{NativeRuntimeBridge.LoadStatusMessage}");

            var meta = NativeRuntimeBridge.CurrentSchema.Game;
            return (true, $"热更新成功：已加载适配 Grim Dawn v{meta.Version} 的 GDSuperFilter.dll（推荐代理: x64/{meta.RecommendedProxy}，{NativeRuntimeBridge.CurrentSchema.Properties.Count} 项属性）");
        }
        catch (Exception ex)
        {
            return (false, $"热更新运行库失败：{ex.Message}");
        }
    }

    public static (bool Ok, string Message) Install(string gameDir, string builtProxyDll, string builtRuntimeDll, string? dataRoot = null)
    {
        if (!File.Exists(builtProxyDll)) return (false, $"找不到编译产物: {builtProxyDll}");
        if (!File.Exists(builtRuntimeDll)) return (false, $"找不到编译产物: {builtRuntimeDll}");

        string x64Dir = Path.Combine(gameDir, "x64");
        if (!Directory.Exists(x64Dir)) return (false, $"找不到游戏 x64 目录: {x64Dir}");

        string root = dataRoot ?? Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter");
        Directory.CreateDirectory(root);
        string dstRuntime = Path.Combine(root, "GDSuperFilter.dll");

        // 先安全热替换并加载运行库，确保接下来的推荐代理与 Marker 100% 来自刚部署的新版 DLL
        try
        {
            NativeRuntimeBridge.ReplaceAndReloadRuntimeDll(builtRuntimeDll, dstRuntime);
        }
        catch (Exception ex)
        {
            return (false, $"部署运行库 GDSuperFilter.dll 失败（请确认游戏已关闭）：{ex.Message}");
        }

        string recMarker = GetRecommendedProxyMarker();
        string proxyFileName = Path.GetFileName(builtProxyDll);
        string dstProxy = Path.Combine(x64Dir, proxyFileName);

        if (File.Exists(dstProxy) && !ContainsAsciiMarker(dstProxy, recMarker))
            return (false, $"游戏 x64/{proxyFileName} 已存在且非 GDSF 代理文件，为避免覆盖其他模组已中止安装");

        File.Copy(builtProxyDll, dstProxy, overwrite: true);
        return (true, $"安装成功：已部署 x64/{proxyFileName} 与 %LOCALAPPDATA%\\GDSuperFilter\\GDSuperFilter.dll");
    }

    public static (bool Ok, string Message) Uninstall(string gameDir, string? dataRoot = null)
    {
        string x64Dir = Path.Combine(gameDir, "x64");
        string recProxy = GetRecommendedProxyFileName();
        string recMarker = GetRecommendedProxyMarker();
        string dstRecProxy = Path.Combine(x64Dir, recProxy);
        if (File.Exists(dstRecProxy) && ContainsAsciiMarker(dstRecProxy, recMarker))
        {
            File.Delete(dstRecProxy);
        }

        string root = dataRoot ?? Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "GDSuperFilter");
        string rt = Path.Combine(root, "GDSuperFilter.dll");
        if (File.Exists(rt))
        {
            try { File.Delete(rt); }
            catch { /* 若已被当前进程加载则保留直至退出或覆盖 */ }
        }

        return (true, "卸载完成（规则方案与日志保留在 %LOCALAPPDATA%\\GDSuperFilter）");
    }

    public static uint ReadPeTimestamp(string pePath)
    {
        using var fs = File.OpenRead(pePath);
        Span<byte> dos = stackalloc byte[64];
        if (fs.Read(dos) < 64) return 0;
        int peOff = BinaryPrimitives.ReadInt32LittleEndian(dos.Slice(0x3C, 4));
        if (peOff < 0 || peOff + 12 > fs.Length) return 0;
        fs.Seek(peOff + 8, SeekOrigin.Begin);
        Span<byte> ts = stackalloc byte[4];
        return fs.Read(ts) == 4 ? BinaryPrimitives.ReadUInt32LittleEndian(ts) : 0;
    }

    public static bool ContainsAsciiMarker(string filePath, string marker)
    {
        byte[] needle = Encoding.ASCII.GetBytes(marker);
        byte[] data = File.ReadAllBytes(filePath);
        return data.AsSpan().IndexOf(needle) >= 0;
    }
}
