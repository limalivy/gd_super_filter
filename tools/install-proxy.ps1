param(
    [switch]$Status,
    [switch]$Install,
    [switch]$Uninstall,
    [string]$GameDir = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$dataRoot = Join-Path $env:LOCALAPPDATA "GDSuperFilter"

if ([string]::IsNullOrWhiteSpace($GameDir)) {
    foreach ($c in @(
        "C:\Program Files (x86)\Steam\steamapps\common\Grim Dawn",
        "C:\Program Files\Steam\steamapps\common\Grim Dawn",
        "D:\SteamLibrary\steamapps\common\Grim Dawn"
    )) {
        if (Test-Path (Join-Path $c "x64\Game.dll")) { $GameDir = $c; break }
    }
}

if ([string]::IsNullOrWhiteSpace($GameDir) -or -not (Test-Path (Join-Path $GameDir "x64\Game.dll"))) {
    Write-Error "未找到 Grim Dawn 安装目录，请通过 -GameDir 指定。"
    exit 1
}

$dstProxy = Join-Path $GameDir "x64\dinput8.dll"
$dstRuntime = Join-Path $dataRoot "GDSuperFilter.dll"

function Test-IsGdsfProxy([string]$path) {
    if (-not (Test-Path $path)) { return $false }
    $ascii = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes($path))
    return $ascii.Contains("GDSF_DINPUT8_PROXY_V1")
}

if ($Uninstall) {
    if (Test-Path $dstProxy) {
        if (-not (Test-IsGdsfProxy $dstProxy)) {
            Write-Error "$dstProxy 不是 GDSF 代理文件，拒绝删除！"
            exit 1
        }
        Remove-Item $dstProxy -Force
        Write-Host "已移除代理: $dstProxy"
    }
    if (Test-Path $dstRuntime) {
        Remove-Item $dstRuntime -Force
        Write-Host "已移除运行库: $dstRuntime"
    }
    Write-Host "卸载完成（规则方案保留在 $dataRoot\profiles）。"
    exit 0
}

if ($Install) {
    $srcProxy = Join-Path $repoRoot "build\dinput8.dll"
    $srcRuntime = Join-Path $repoRoot "build\GDSuperFilter.dll"
    if (-not (Test-Path $srcProxy) -or -not (Test-Path $srcRuntime)) {
        Write-Error "找不到 build\dinput8.dll 或 build\GDSuperFilter.dll，请先运行 .\build.ps1"
        exit 1
    }
    if ((Test-Path $dstProxy) -and -not (Test-IsGdsfProxy $dstProxy)) {
        Write-Error "$dstProxy 已存在且非 GDSF 代理，为避免覆盖其他模组已中止安装！"
        exit 1
    }
    New-Item -ItemType Directory -Force -Path $dataRoot, (Join-Path $dataRoot "profiles"), (Join-Path $dataRoot "providers"), (Join-Path $dataRoot "logs") | Out-Null
    Copy-Item $srcRuntime $dstRuntime -Force
    Copy-Item $srcProxy $dstProxy -Force
    Write-Host "安装成功:"
    Write-Host "  代理 DLL : $dstProxy"
    Write-Host "  核心运行库: $dstRuntime"
    exit 0
}

# 默认 -Status
Write-Host "Grim Dawn 目录 : $GameDir"
Write-Host "代理状态       : $(if (Test-IsGdsfProxy $dstProxy) { '已安装 (GDSF dinput8.dll)' } elseif (Test-Path $dstProxy) { '存在非 GDSF 的 dinput8.dll' } else { '未安装' })"
Write-Host "运行库状态     : $(if (Test-Path $dstRuntime) { "已部署 ($dstRuntime)" } else { '未部署' })"
Write-Host "GDIB 共存检查  : $(if (Test-Path (Join-Path $GameDir 'x64\winmm.dll')) { '检测到 x64\winmm.dll，与 dinput8.dll 互不冲突' } else { '无冲突' })"
