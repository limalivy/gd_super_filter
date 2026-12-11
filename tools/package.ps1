param(
    [string]$OutputDir = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$gv = Get-Content (Join-Path $repoRoot "game-version.json") -Raw | ConvertFrom-Json
$gameVersion = $gv.gameVersion
if ([string]::IsNullOrWhiteSpace($gameVersion)) {
    throw "game-version.json 缺少 gameVersion"
}

$appOut = Join-Path $repoRoot "app\GDSuperFilter.App\bin\Release\net9.0-windows"
$rtDll = Join-Path $repoRoot "build\GDSuperFilter.dll"
$pxDll = Join-Path $repoRoot "build\dinput8.dll"
if (-not (Test-Path (Join-Path $appOut "GDSuperFilterApp.exe"))) {
    throw "找不到桌面端编译产物，请先运行 .\build.ps1"
}
if (-not (Test-Path $rtDll) -or -not (Test-Path $pxDll)) {
    throw "找不到原生编译产物 build\GDSuperFilter.dll 或 build\dinput8.dll，请先运行 .\build.ps1"
}

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $repoRoot "build\dist"
}
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

$stageRoot = Join-Path $OutputDir "stage_GDSuperFilter-v$gameVersion"
if (Test-Path $stageRoot) {
    Remove-Item $stageRoot -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stageRoot | Out-Null

# 1) 拷贝桌面端可执行程序及运行时依赖（排除调试符号与 XML 文档）
Get-ChildItem $appOut -File | Where-Object {
    $_.Extension -ne ".pdb" -and $_.Extension -ne ".xml"
} | ForEach-Object {
    Copy-Item $_.FullName -Destination $stageRoot -Force
}

foreach ($sub in @("Assets", "native")) {
    $src = Join-Path $appOut $sub
    if (Test-Path $src) {
        Copy-Item $src -Destination (Join-Path $stageRoot $sub) -Recurse -Force
    }
}

# 仅保留 x64 WebView2Loader
$wvX64 = Join-Path $appOut "runtimes\win-x64"
if (Test-Path $wvX64) {
    $dstWv = Join-Path $stageRoot "runtimes\win-x64"
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstWv) | Out-Null
    Copy-Item $wvX64 -Destination $dstWv -Recurse -Force
}

# 2) 附带预设示例、对外 C ABI 头文件与说明文档
$dstPresets = Join-Path $stageRoot "presets"
New-Item -ItemType Directory -Force -Path $dstPresets | Out-Null
Copy-Item (Join-Path $repoRoot "presets\default_endgame.gdsf") -Destination $dstPresets -Force

$dstSpec = Join-Path $stageRoot "spec"
New-Item -ItemType Directory -Force -Path $dstSpec | Out-Null
Copy-Item (Join-Path $repoRoot "spec\gdsf_ext_abi.h") -Destination $dstSpec -Force

Copy-Item (Join-Path $repoRoot "README.md") -Destination $stageRoot -Force

$zipName = "GDSuperFilter-v$gameVersion.zip"
$zipPath = Join-Path $OutputDir $zipName
if (Test-Path $zipPath) {
    Remove-Item $zipPath -Force
}

Compress-Archive -Path (Join-Path $stageRoot "*") -DestinationPath $zipPath -CompressionLevel Optimal
Remove-Item $stageRoot -Recurse -Force

# 同步输出独立的 GDSuperFilter.dll（供老版本桌面端一键热更新导入）
Copy-Item $rtDll -Destination (Join-Path $OutputDir "GDSuperFilter.dll") -Force

Write-Output $zipPath
