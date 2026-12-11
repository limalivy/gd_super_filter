param(
    [Parameter(Mandatory)]
    [string]$PackagePath,
    [string]$RuntimeDllPath = ""
)

$ErrorActionPreference = 'Stop'
if ($env:GITHUB_EVENT_NAME -ne 'push' -or $env:GITHUB_REF -cne 'refs/heads/main' -or
    $env:GITHUB_REPOSITORY -notmatch '^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$' -or
    $env:GITHUB_SHA -notmatch '^[0-9a-f]{40}$' -or -not $env:GH_TOKEN) {
    throw '发布脚本需要 main 分支的 GitHub Actions push 事件和发布令牌'
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$gv = Get-Content (Join-Path $repoRoot 'game-version.json') -Raw | ConvertFrom-Json
$gameVersion = $gv.gameVersion
$baseTag = "v$gameVersion"

$pkg = Get-Item -LiteralPath $PackagePath
if ($pkg.PSIsContainer -or $pkg.Name -cne "GDSuperFilter-$baseTag.zip") {
    throw "发布输入必须为 GDSuperFilter-$baseTag.zip"
}

$repo = $env:GITHUB_REPOSITORY
$commit = $env:GITHUB_SHA
$tagPattern = [regex]::new('^' + [regex]::Escape($baseTag) + '(?:-bugfix\.([1-9][0-9]*))?$')

$tagJson = gh api --paginate --slurp "repos/$repo/tags?per_page=100"
if ($LASTEXITCODE -ne 0) { throw '无法读取 GitHub 标签' }
$relJson = gh api --paginate --slurp "repos/$repo/releases?per_page=100"
if ($LASTEXITCODE -ne 0) { throw '无法读取 GitHub Releases' }

$tags = @{}
foreach ($page in ($tagJson | ConvertFrom-Json -NoEnumerate)) {
    foreach ($item in $page) {
        if ($tagPattern.IsMatch($item.name)) {
            $tags[$item.name] = $item.commit.sha
        }
    }
}
$releases = @{}
foreach ($page in ($relJson | ConvertFrom-Json -NoEnumerate)) {
    foreach ($item in $page) {
        if ($tagPattern.IsMatch($item.tag_name)) {
            $releases[$item.tag_name] = $item
        }
    }
}

$tag = $null
$lastRev = -1L
foreach ($existing in (@($tags.Keys) + @($releases.Keys) | Sort-Object -Unique)) {
    $suffix = $tagPattern.Match($existing).Groups[1]
    $rev = if ($suffix.Success) { [long]$suffix.Value } else { 0L }
    $lastRev = [Math]::Max($lastRev, $rev)
    if ($tags[$existing] -eq $commit) {
        if ($tag) { throw "提交 $commit 存在多个发布标签" }
        $tag = $existing
    }
}

if (-not $tag) {
    $tag = $baseTag
    if ($lastRev -ge 0) { $tag += "-bugfix.$($lastRev + 1)" }
    gh api --method POST --silent "repos/$repo/git/refs" -f "ref=refs/tags/$tag" -f "sha=$commit"
    if ($LASTEXITCODE -ne 0) { throw "无法创建发布标签 $tag" }
}

$assetName = "GDSuperFilter-$tag.zip"
$release = $releases[$tag]
if ($release -and -not $release.draft) {
    $existingAsset = $release.assets | Where-Object { $_.name -ceq $assetName -and $_.state -eq 'uploaded' }
    if (-not $existingAsset) { throw "已发布的 $tag 缺少 $assetName" }
    Write-Output "提交 $commit 已发布为 $tag"
    return
}

$assetPath = Join-Path $pkg.DirectoryName $assetName
if ($assetName -cne $pkg.Name) {
    Copy-Item -LiteralPath $pkg.FullName -Destination $assetPath -Force
}

$uploadFiles = @($assetPath)
if (-not [string]::IsNullOrWhiteSpace($RuntimeDllPath) -and (Test-Path -LiteralPath $RuntimeDllPath)) {
    $uploadFiles += (Resolve-Path -LiteralPath $RuntimeDllPath).Path
}

if ($release) {
    gh release upload $tag @uploadFiles --clobber --repo $repo
    if ($LASTEXITCODE -ne 0) { throw "无法上传发布附件 $assetName" }
    gh release edit $tag --draft=false --repo $repo
} else {
    $notes = @"
适配 Grim Dawn v$gameVersion（Steam x64）。

- **完整压缩包**：``$assetName``（解压后运行 ``GDSuperFilterApp.exe``，需 Windows .NET 9 Desktop Runtime）
- **独立运行库热更新**：已安装旧版桌面端可直接下载单独附带的 ``GDSuperFilter.dll``，在「扩展与安装诊断」页点击「导入新版运行库 DLL (热更新)」即可升级。
- **可选配套仓库联动**：如需使用 ``ext.stash.*`` 仓库库存/最优属性过滤，可配合安装 [GDIB](https://github.com/limalivy/gdia)（与 GDSF 正交共存）。

构建提交：``$commit``
"@
    gh release create $tag @uploadFiles --verify-tag --repo $repo --title "GDSuperFilter $tag" --notes $notes
}
if ($LASTEXITCODE -ne 0) { throw "无法发布 $tag" }
