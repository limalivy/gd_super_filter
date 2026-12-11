param(
    [switch]$Offline,
    [switch]$RequireGame,
    [string]$GameDir = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not [string]::IsNullOrWhiteSpace($env:MINGW_BIN) -and (Test-Path (Join-Path $env:MINGW_BIN "objdump.exe"))) {
    $env:PATH = "$($env:MINGW_BIN);$env:PATH"
} elseif (-not (Get-Command objdump -ErrorAction SilentlyContinue)) {
    $mingw = "C:\ProgramData\mingw64\mingw64\bin"
    if (Test-Path (Join-Path $mingw "objdump.exe")) { $env:PATH = "$mingw;$env:PATH" }
}

Write-Host "=== [1/6] 架构隔离门禁：检查 native/src/vm/ 零平台/UI/Hook/Game适配依赖 ==="
$forbidden = @('windows\.h', 'd3d11\.h', 'dxgi\.h', 'MinHook\.h', 'imgui\.h', '#include\s*"game/')
$vmFiles = Get-ChildItem (Join-Path $repoRoot "native\src\vm") -File
foreach ($f in $vmFiles) {
    $txt = Get-Content $f.FullName -Raw
    foreach ($pat in $forbidden) {
        if ($txt -match $pat) {
            Write-Error "架构隔离失败：$($f.Name) 包含禁用头文件 '$pat'"
            exit 1
        }
    }
}
Write-Host "PASS: native/src/vm/ 保持 100% 纯 C++17 隔离 ($($vmFiles.Count) 个文件)"

Write-Host "=== [2/6] 符号表静态门禁：检查 symbols.cpp 零非零 RVA ==="
$symCpp = Get-Content (Join-Path $repoRoot "native\src\game\symbols.cpp") -Raw
$matches = [regex]::Matches($symCpp, '\{"(Game\.dll|Engine\.dll)",\s*"([^"]+)",\s*(0x[0-9A-Fa-f]+|\d+),')
if ($matches.Count -lt 60) {
    Write-Error "symbols.cpp 导出符号数量异常: $($matches.Count)"
    exit 1
}
$symByMod = @{ "Game.dll" = @(); "Engine.dll" = @() }
foreach ($m in $matches) {
    $mod = $m.Groups[1].Value
    $name = $m.Groups[2].Value
    $rva = $m.Groups[3].Value
    if ($rva -ne "0" -and $rva -ne "0x0") {
        Write-Error "禁止硬编码非零 RVA: $mod :: $name -> $rva"
        exit 1
    }
    $symByMod[$mod] += $name
}
Write-Host "PASS: 解析到 $($matches.Count) 条符号（Game.dll=$($symByMod['Game.dll'].Count), Engine.dll=$($symByMod['Engine.dll'].Count)），全部 RVA=0"

Write-Host "=== [3/6] 校验编译产物导出表 (GDSuperFilter.dll, sample_stash_provider.dll & dinput8.dll) ==="
$rtDll = Join-Path $repoRoot "build\GDSuperFilter.dll"
$pxDll = Join-Path $repoRoot "build\dinput8.dll"
$spDll = Join-Path $repoRoot "build\sample_stash_provider.dll"
$dumper = Join-Path $repoRoot "build\gdsf_schema_dump.exe"
if (-not (Test-Path $rtDll) -or -not (Test-Path $pxDll) -or -not (Test-Path $spDll) -or -not (Test-Path $dumper)) {
    Write-Error "缺少编译产物，请先运行 .\build.ps1"
    exit 1
}
$rtExports = (& objdump -p $rtDll) -join "`n"
$expectedRtExports = @(
    "gdsf_attach_game",
    "gdsf_is_game_attached",
    "gdsf_get_schema_json",
    "gdsf_register_provider",
    "gdsf_unregister_provider",
    "gdsf_get_providers_json",
    "gdsf_inspect_provider_dll_json",
    "gdsf_verify_sfbin",
    "gdsf_simulate_sfbin",
    "gdsf_parse_profile_json",
    "gdsf_parse_rules_json",
    "gdsf_format_profile_gdsf",
    "gdsf_format_rule_gdsf",
    "gdsf_check_rule_json",
    "gdsf_compile_profile_json",
    "gdsf_compile_gdsf_text",
    "gdsf_inspect_game_dir_json",
    "gdsf_set_catalog_map_json"
)
foreach ($exp in $expectedRtExports) {
    if ($rtExports -notmatch [regex]::Escape($exp)) {
        Write-Error "GDSuperFilter.dll 缺少必需导出: $exp"
        exit 1
    }
}
$spExports = (& objdump -p $spDll) -join "`n"
if ($spExports -notmatch [regex]::Escape("gdsf_export_provider")) {
    Write-Error "sample_stash_provider.dll 缺少必需导出: gdsf_export_provider"
    exit 1
}
$pxExports = (& objdump -p $pxDll) -join "`n"
foreach ($exp in @("DirectInput8Create", "DllCanUnloadNow", "DllGetClassObject", "DllRegisterServer", "DllUnregisterServer", "GetdfDIJoystick")) {
    if ($pxExports -notmatch [regex]::Escape($exp)) {
        Write-Error "dinput8.dll 缺少必需导出: $exp"
        exit 1
    }
}
$pxAscii = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes($pxDll))
if ($pxAscii -notmatch "GDSF_DINPUT8_PROXY_V1") {
    Write-Error "dinput8.dll 缺少身份标记 GDSF_DINPUT8_PROXY_V1"
    exit 1
}
Write-Host "PASS: GDSuperFilter.dll (18 个无状态编译/语法/诊断/Provider C ABI 导出)、sample_stash_provider.dll 与 dinput8.dll 全部匹配"

# 架构防退化门禁：严禁在 C# 桌面端重新引入 .sfbin Opcode 或第二套字节码编译器
$coreCsFiles = Get-ChildItem (Join-Path $repoRoot "app\GDSuperFilter.Core") -Recurse -Filter "*.cs"
foreach ($cf in $coreCsFiles) {
    $cTxt = Get-Content $cf.FullName -Raw
    if ($cTxt -match 'enum\s+Opcode\b') {
        Write-Error "架构约束失败：$($cf.Name) 不得定义 .sfbin Opcode（编译器已收敛至 GDSuperFilter.dll）"
        exit 1
    }
}

Write-Host "=== [4/6] DLL 权威 Schema 实时自检门禁（防属性描述与游戏/配置漂移）==="
$tmpSchema = Join-Path $env:TEMP "gdsf_live_schema_check.json"
& $dumper $rtDll $tmpSchema $spDll
if ($LASTEXITCODE -ne 0) {
    Write-Error "实时加载 GDSuperFilter.dll 导出 Schema 失败！"
    exit 1
}
$fallbackPath = Join-Path $repoRoot "app\GDSuperFilter.Core\Resources\fallback_runtime_schema.json"
$liveText = Get-Content $tmpSchema -Raw -Encoding UTF8
$fallbackText = Get-Content $fallbackPath -Raw -Encoding UTF8
if ($liveText -ne $fallbackText) {
    Write-Error "fallback_runtime_schema.json 与最新编译的 GDSuperFilter.dll 导出不一致，请重新运行 .\build.ps1"
    exit 1
}
$schemaObj = $liveText | ConvertFrom-Json
$gv = Get-Content (Join-Path $repoRoot "game-version.json") -Raw | ConvertFrom-Json
$vmSpec = Get-Content (Join-Path $repoRoot "spec\vm_spec.json") -Raw | ConvertFrom-Json

if ($schemaObj.game.version -ne $gv.gameVersion) {
    Write-Error "DLL Schema 游戏版本 ($($schemaObj.game.version)) 与 game-version.json ($($gv.gameVersion)) 不一致！请按 docs/game-update-checklist.md 复核全部属性与偏移。"
    exit 1
}
if ($schemaObj.vmSpec.formatVersion -ne $vmSpec.formatVersion -or
    $schemaObj.vmSpec.vmSpecVersion -ne $vmSpec.vmSpecVersion -or
    $schemaObj.vmSpec.maxAggregateItems -ne $vmSpec.maxAggregateItems) {
    Write-Error "DLL Schema vmSpec 与 spec/vm_spec.json 不一致！"
    exit 1
}
# 强制核对实证关键属性 ID（确保 DLL 描述与 Game.dll 实证表 100% 一致）
$propMap = @{}
foreach ($p in $schemaObj.properties) { $propMap[$p.key] = $p }
$empiricalChecks = @(
    @{ k="res.pierce";   b="combat_stat"; a=8;  x=4 },
    @{ k="res.poison";   b="combat_stat"; a=8;  x=7 },
    @{ k="res.vit";      b="combat_stat"; a=8;  x=9 },
    @{ k="res.chaos";    b="combat_stat"; a=8;  x=10 },
    @{ k="res.aether";   b="combat_stat"; a=8;  x=11 },
    @{ k="res.bleed";    b="combat_stat"; a=8;  x=15 },
    @{ k="res.stun";     b="combat_stat"; a=8;  x=42 },
    @{ k="dmg.all";      b="combat_stat"; a=2;  x=60 },
    @{ k="dmg.crit";     b="combat_stat"; a=2;  x=59 },
    @{ k="dmg_dur.burn"; b="combat_stat"; a=11; x=6 },
    @{ k="res_dur.poison";b="combat_stat";a=12; x=7 },
    @{ k="armor";        b="combat_stat"; a=3;  x=38 },
    @{ k="racial_dmg.chthonic"; b="racial_dmg"; a=4; x=0 },
    @{ k="life_regen";   b="char_stat";   a=6;  x=0 },
    @{ k="dodge";        b="char_stat";   a=27; x=0 },
    @{ k="pet.dmg_all";  b="pet_combat_stat"; a=2; x=60 },
    @{ k="pet.res.convert"; b="pet_combat_stat"; a=8; x=51 }
)
foreach ($chk in $empiricalChecks) {
    $p = $propMap[$chk.k]
    if ($null -eq $p -or $p.binding -ne $chk.b -or $p.a -ne $chk.a -or $p.b -ne $chk.x) {
        Write-Error "属性实证门禁失败：$($chk.k) 与 Game.dll 实证表不一致！请核对 native/src/vm/runtime_schema.cpp 与 docs/stat-system-analysis.md"
        exit 1
    }
}
Remove-Item $tmpSchema -Force -ErrorAction SilentlyContinue
Write-Host "PASS: DLL 权威 Schema ($($schemaObj.properties.Count) 项属性) 与 fallback 快照、game-version.json、vm_spec.json 及 Game.dll 实证 ID 100% 一致"

Write-Host "=== [5/6] Blockly 双向一致与 V3 集合积木门禁 ==="
& node (Join-Path $repoRoot "tools\verify-blockly-parity.mjs")
if ($LASTEXITCODE -ne 0) {
    Write-Error "verify-blockly-parity.mjs 门禁失败"
    exit 1
}

Write-Host "=== [6/6] 游戏二进制导出与版本指纹核对 (Game.dll & Engine.dll) ==="
if ($Offline -and -not $RequireGame) {
    Write-Host "SKIP: -Offline 模式跳过本机游戏 DLL 检查"
    exit 0
}

if ([string]::IsNullOrWhiteSpace($GameDir)) {
    $candidates = @(
        "C:\Program Files (x86)\Steam\steamapps\common\Grim Dawn",
        "C:\Program Files\Steam\steamapps\common\Grim Dawn",
        "D:\SteamLibrary\steamapps\common\Grim Dawn"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c "x64\Game.dll")) { $GameDir = $c; break }
    }
}

if ([string]::IsNullOrWhiteSpace($GameDir) -or -not (Test-Path (Join-Path $GameDir "x64\Game.dll"))) {
    if ($RequireGame) {
        Write-Error "未找到 Grim Dawn 安装目录（-RequireGame 已开启）"
        exit 1
    }
    Write-Host "SKIP: 本机未检测到 Grim Dawn，跳过实机 DLL 导出核对"
    exit 0
}

foreach ($modMeta in $schemaObj.game.modules) {
    $mod = $modMeta.name
    $dllPath = Join-Path $GameDir "x64\$mod"
    $info = Get-Item $dllPath
    if ($info.Length -ne $modMeta.size) {
        Write-Error "$mod 大小与 DLL Schema 不匹配 (实际=$($info.Length), DLL期望=$($modMeta.size))！游戏可能已更新，请按 docs/game-update-checklist.md 复核导出、偏移与全部属性描述后更新 runtime_schema.h/cpp！"
        exit 1
    }

    $dump = & objdump -p $dllPath
    $exportSet = New-Object 'System.Collections.Generic.HashSet[string]'
    foreach ($line in $dump) {
        if ($line -match '^\s+\[\s*\d+\]\s+\+base\[\s*\d+\]\s+[0-9A-Fa-f]+\s+(\S+)$' -or
            $line -match '^\s+\[\s*\d+\]\s+(\S+)$') {
            [void]$exportSet.Add($Matches[1])
        }
    }

    $missing = @()
    foreach ($sym in $symByMod[$mod]) {
        if (-not $exportSet.Contains($sym)) { $missing += $sym }
    }
    if ($missing.Count -gt 0) {
        Write-Error "$mod 缺失 $($missing.Count) 个导出符号: $($missing -join ', ')"
        exit 1
    }
    Write-Host "PASS: $mod 大小=$($info.Length) 匹配 DLL Schema，全部 $($symByMod[$mod].Count)/$($symByMod[$mod].Count) 个导出精确命中！"
}
