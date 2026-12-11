param(
    [switch]$Test,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$repoRoot = $PSScriptRoot
if (-not [string]::IsNullOrWhiteSpace($env:MINGW_BIN) -and (Test-Path (Join-Path $env:MINGW_BIN "g++.exe"))) {
    $env:PATH = "$($env:MINGW_BIN);$env:PATH"
} elseif (-not (Get-Command g++ -ErrorAction SilentlyContinue)) {
    $mingw = "C:\ProgramData\mingw64\mingw64\bin"
    if (Test-Path (Join-Path $mingw "g++.exe")) { $env:PATH = "$mingw;$env:PATH" }
}

if ($Clean -and (Test-Path (Join-Path $repoRoot "build"))) {
    Remove-Item (Join-Path $repoRoot "build") -Recurse -Force
}

$buildDir = Join-Path $repoRoot "build"
$objDir = Join-Path $buildDir "obj"
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

Push-Location $repoRoot
try {
    Write-Host "=== [1/3] 编译原生 C++17 模块 (GDSuperFilter.dll + dinput8.dll) ==="

    $mhC = @(
        "third_party\minhook-1.3.3\src\buffer.c",
        "third_party\minhook-1.3.3\src\hook.c",
        "third_party\minhook-1.3.3\src\trampoline.c",
        "third_party\minhook-1.3.3\src\hde\hde32.c",
        "third_party\minhook-1.3.3\src\hde\hde64.c"
    )
    $objs = @()
    foreach ($f in $mhC) {
        $o = Join-Path $objDir ([System.IO.Path]::GetFileNameWithoutExtension($f) + ".o")
        & gcc -O2 -c $f -I third_party\minhook-1.3.3\include -o $o
        if ($LASTEXITCODE -ne 0) { throw "gcc failed: $f" }
        $objs += $o
    }

    $imguiCpp = @(
        "third_party\imgui\imgui.cpp",
        "third_party\imgui\imgui_draw.cpp",
        "third_party\imgui\imgui_tables.cpp",
        "third_party\imgui\imgui_widgets.cpp",
        "third_party\imgui\backends\imgui_impl_dx11.cpp",
        "third_party\imgui\backends\imgui_impl_win32.cpp"
    )
    foreach ($f in $imguiCpp) {
        $o = Join-Path $objDir ([System.IO.Path]::GetFileNameWithoutExtension($f) + ".o")
        & g++ -std=c++17 -O2 -c $f -I third_party\imgui -I third_party\imgui\backends -o $o
        if ($LASTEXITCODE -ne 0) { throw "g++ failed: $f" }
        $objs += $o
    }

    $nativeCpp = @(
        "native\src\vm\runtime_schema.cpp",
        "native\src\vm\verifier.cpp",
        "native\src\vm\ext_registry.cpp",
        "native\src\vm\prop_table.cpp",
        "native\src\vm\vm.cpp",
        "native\src\vm\sim_bridge.cpp",
        "native\src\vm\gdsf_ast.cpp",
        "native\src\vm\gdsf_typechecker.cpp",
        "native\src\vm\gdsf_syntax.cpp",
        "native\src\vm\gdsf_compiler.cpp",
        "native\src\app\logger.cpp",
        "native\src\game\symbols.cpp",
        "native\src\game\game_enum_bridge.cpp",
        "native\src\game\item_inspector.cpp",
        "native\src\game\replica_evaluator.cpp",
        "native\src\game\beam_manager.cpp",
        "native\src\app\runtime.cpp",
        "native\src\game\hooks.cpp",
        "native\src\ui\overlay.cpp",
        "native\src\app\main.cpp"
    )
    foreach ($f in $nativeCpp) {
        $o = Join-Path $objDir (($f -replace '[\\\/]', '_') + ".o")
        & g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -DGDSF_BUILDING_DLL=1 -c $f -I native\src -I spec -I third_party\minhook-1.3.3\include -I third_party\imgui -I third_party\imgui\backends -o $o
        if ($LASTEXITCODE -ne 0) { throw "g++ failed: $f" }
        $objs += $o
    }

    & g++ -shared -o build\GDSuperFilter.dll @objs -static -static-libgcc -static-libstdc++ -ld3d11 -ldxgi -ld3dcompiler -lole32 -luuid -lgdi32 -luser32 -ldwmapi -lpsapi
    if ($LASTEXITCODE -ne 0) { throw "link GDSuperFilter.dll failed" }

    & g++ -std=c++17 -O2 -Wall -Wno-attributes -shared native\src\proxy\dinput8_proxy.cpp -o build\dinput8.dll -static -static-libgcc -static-libstdc++
    if ($LASTEXITCODE -ne 0) { throw "build dinput8.dll failed" }

    & g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -shared tests\sample_provider.cpp -I spec -o build\sample_stash_provider.dll -static -static-libgcc -static-libstdc++
    if ($LASTEXITCODE -ne 0) { throw "build sample_stash_provider.dll failed" }

    & g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter tests\schema_dump.cpp -I spec -o build\gdsf_schema_dump.exe -static -static-libgcc -static-libstdc++
    if ($LASTEXITCODE -ne 0) { throw "build gdsf_schema_dump.exe failed" }

    & g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter tests\vm_tests.cpp native\src\vm\runtime_schema.cpp native\src\vm\verifier.cpp native\src\vm\ext_registry.cpp native\src\vm\prop_table.cpp native\src\vm\vm.cpp native\src\vm\sim_bridge.cpp native\src\vm\gdsf_ast.cpp native\src\vm\gdsf_typechecker.cpp native\src\vm\gdsf_syntax.cpp native\src\vm\gdsf_compiler.cpp -I native\src -I spec -o build\vm_tests.exe -static -static-libgcc -static-libstdc++
    if ($LASTEXITCODE -ne 0) { throw "build vm_tests.exe failed" }

    & g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter tests\game_abi_test.cpp native\src\vm\runtime_schema.cpp native\src\game\symbols.cpp native\src\game\game_enum_bridge.cpp native\src\app\logger.cpp -I native\src -I spec -o build\game_abi_tests.exe -static -static-libgcc -static-libstdc++
    if ($LASTEXITCODE -ne 0) { throw "build game_abi_tests.exe failed" }

    # 从编译出的真实 GDSuperFilter.dll 自动导出兜底 Schema 快照（单一事实来源，绝不手写）
    $fallbackSchemaDir = "app\GDSuperFilter.Core\Resources"
    New-Item -ItemType Directory -Force -Path $fallbackSchemaDir | Out-Null
    & .\build\gdsf_schema_dump.exe build\GDSuperFilter.dll "$fallbackSchemaDir\fallback_runtime_schema.json" build\sample_stash_provider.dll
    if ($LASTEXITCODE -ne 0) { throw "gdsf_schema_dump failed" }

    Write-Host "=== [2/3] 编译 .NET 9 WPF 桌面应用与编译器 (Release) ==="
    & dotnet build app\GDSuperFilter.sln -c Release --nologo
    if ($LASTEXITCODE -ne 0) { throw "dotnet build failed" }

    # 将原生 DLL 同步拷贝到桌面端 Release 输出目录的 native 子目录（避免代理 dinput8.dll 被桌面进程自身误加载）
    $appOut = "app\GDSuperFilter.App\bin\Release\net9.0-windows"
    $appNative = Join-Path $appOut "native"
    New-Item -ItemType Directory -Force -Path $appNative | Out-Null
    Copy-Item build\GDSuperFilter.dll $appNative -Force
    Copy-Item build\dinput8.dll $appNative -Force
    # 若旧版输出目录残留 dinput8.dll 则尝试清理
    Remove-Item (Join-Path $appOut "dinput8.dll") -Force -ErrorAction SilentlyContinue
    Copy-Item build\GDSuperFilter.dll $appOut -Force

    if ($Test) {
        Write-Host "=== [3/3] 执行全套游戏外自动化测试 ==="
        & .\build\vm_tests.exe
        if ($LASTEXITCODE -ne 0) { throw "vm_tests failed" }

        & .\build\game_abi_tests.exe
        if ($LASTEXITCODE -ne 0) { throw "game_abi_tests failed" }

        & dotnet test app\GDSuperFilter.Tests\GDSuperFilter.Tests.csproj -c Release --no-build --nologo --verbosity normal
        if ($LASTEXITCODE -ne 0) { throw "dotnet test failed" }

        & .\tools\verify-game-abi.ps1
        if ($LASTEXITCODE -ne 0) { throw "verify-game-abi failed" }

        Write-Host "`nALL BUILD & OFFLINE AUTOMATED TESTS PASSED!" -ForegroundColor Green
    }
    else {
        Write-Host "`nBUILD SUCCEEDED!" -ForegroundColor Green
    }
}
finally {
    Pop-Location
}
