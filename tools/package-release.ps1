param(
    [string]$Version = '1.7.5',
    [Parameter(Mandatory = $true)][string]$BuildDirectory,
    [Parameter(Mandatory = $true)][string]$VerifyDirectory,
    [string]$SmokeReport
)
$ErrorActionPreference = 'Stop'

# Produces the release folder beside the existing ones:
#   加速补丁\<Version>-Release-本地最新-<stamp>\
#     加速补丁安装器-<Version>.exe
#     加速补丁-<Version>-Release-本地最新.zip   (installer only)
#     源码-<Version>-本地最新.zip               (source/ files, flat)
#     source-sha256.json / build-manifest.json / SHA256SUMS.txt
#     results.json / verify.log / 构建说明.txt
$sourceRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\source'))
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$projectRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot '..'))
$buildRoot = [IO.Path]::GetFullPath($BuildDirectory)
$verifyRoot = [IO.Path]::GetFullPath($VerifyDirectory)
$releaseRoot = Join-Path $projectRoot '加速补丁'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$releaseDir = Join-Path $releaseRoot ("{0}-Release-本地最新-{1}" -f $Version, $stamp)


function Get-Sha256([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

# --- installer ------------------------------------------------------------
$installerSource = Join-Path $buildRoot 'package\加速补丁安装器.exe'
if (!(Test-Path -LiteralPath $installerSource)) { throw "installer not found: $installerSource" }
$results = @(Get-Content -LiteralPath (Join-Path $verifyRoot 'results.json') -Raw | ConvertFrom-Json)
$contracts = Join-Path $verifyRoot 'required-contracts.json'
$contract = Get-Content -LiteralPath $contracts -Raw | ConvertFrom-Json
if ($contract.Passed -ne $true -or $contract.PackageVersion -ne $Version -or
    (Get-Item -LiteralPath $installerSource).VersionInfo.ProductVersion -ne $Version -or
    $contract.InstallerSHA256 -ne (Get-Sha256 $installerSource)) {
    throw 'Installer identity does not match a passed verification run.'
}
$TestsPassed = @($results | Where-Object { $_.ExitCode -eq 0 }).Count
$TestsFailed = $results.Count - $TestsPassed
if ($TestsFailed -or !$TestsPassed -or !$contract.Required.Count) { throw 'Missing or failed tests.' }
foreach ($name in ($contract.Required + @('64-EngineTests','65-EngineTests','66-EngineTests','InstallerTransactions'))) {
    if (@($results | Where-Object { $_.Test -eq $name }).Count -ne 1) { throw "Invalid test evidence: $name" }
}
New-Item -ItemType Directory -Path $releaseDir | Out-Null
$device = '未进行游戏启动测试'
if ($SmokeReport) {
    $smoke = Get-Content -LiteralPath $SmokeReport -Raw | ConvertFrom-Json
    if ($smoke.InstallerSHA256 -ne $contract.InstallerSHA256 -or !$smoke.Passed) { throw 'Invalid smoke report' }
    Copy-Item -LiteralPath $SmokeReport -Destination (Join-Path $releaseDir 'runtime-smoke.json')
    $device = '三基底副本升级与启动检查通过，未完成整关游玩验收'
}
$installerName = "加速补丁安装器-$Version.exe"
$installerPath = Join-Path $releaseDir $installerName
Copy-Item -LiteralPath $installerSource -Destination $installerPath -Force

Add-Type -AssemblyName System.IO.Compression.FileSystem
$releaseZip = Join-Path $releaseDir ("加速补丁-{0}-Release-本地最新.zip" -f $Version)
if (Test-Path -LiteralPath $releaseZip) { Remove-Item -LiteralPath $releaseZip -Force }
$zip = [IO.Compression.ZipFile]::Open($releaseZip, 'Create')
try {
    [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $zip, $installerPath, $installerName,
        [IO.Compression.CompressionLevel]::Optimal) | Out-Null
} finally { $zip.Dispose() }

# --- sources --------------------------------------------------------------
$sourceFiles = Get-ChildItem -LiteralPath $sourceRoot -File |
    Where-Object { $_.Extension -notin '.obj', '.res', '.exe', '.dll', '.pdb', '.ilk', '.map', '.log' } |
    Sort-Object Name
$sourceZip = Join-Path $releaseDir ("源码-{0}-本地最新.zip" -f $Version)
if (Test-Path -LiteralPath $sourceZip) { Remove-Item -LiteralPath $sourceZip -Force }
$zip = [IO.Compression.ZipFile]::Open($sourceZip, 'Create')
try {
    foreach ($file in $sourceFiles) {
        $entry = $zip.CreateEntry($file.Name, [IO.Compression.CompressionLevel]::Optimal)
        $stream = $entry.Open()
        try {
            $bytes = [IO.File]::ReadAllBytes($file.FullName)
            $stream.Write($bytes, 0, $bytes.Length)
        } finally { $stream.Dispose() }
    }
} finally { $zip.Dispose() }

$shaList = @()
foreach ($file in $sourceFiles) {
    $shaList += [pscustomobject]@{ path = $file.Name; sha256 = (Get-Sha256 $file.FullName) }
}
$shaPath = Join-Path $releaseDir 'source-sha256.json'
[IO.File]::WriteAllText($shaPath, ($shaList | ConvertTo-Json -Depth 3), (New-Object Text.UTF8Encoding $true))

# --- verification evidence ------------------------------------------------
$resultsPath = Join-Path $releaseDir 'results.json'
$verifyLogPath = Join-Path $releaseDir 'verify.log'
Copy-Item -LiteralPath (Join-Path $verifyRoot 'results.json') -Destination $resultsPath
Copy-Item -LiteralPath $contracts -Destination (Join-Path $releaseDir 'required-contracts.json')
$lines = @($results | ForEach-Object { 'PASS ' + $_.Test })
$lines += "All $TestsPassed test groups passed."
$lines | Set-Content -LiteralPath $verifyLogPath -Encoding utf8

# --- manifest -------------------------------------------------------------
Push-Location $repoRoot
try {
    $modified = @(& git status --porcelain 2>$null |
        ForEach-Object { $_.Substring(3) } |
        Where-Object { $_ -notmatch 'build-|verify-|\.tmp$' })
} finally { Pop-Location }
$sourceState = if ($modified.Count) { 'LocalModified' } else { 'Clean' }
$verification = [ordered]@{
    PhaseCall = 'Guarded bridge for all profiles, independent 6.4 counters'
    LegacyOptions = 'Composite turn notice and store operands, rollback on failure'
    DeviceValidation = $device
}
$manifest = [ordered]@{
    Version = $Version
    BuiltAt = (Get-Date).ToString('o')
    SourceDirectory = $sourceRoot
    SourceState = $sourceState
    ModifiedFiles = $modified
    BuildDirectory = $buildRoot
    Configuration = 'Windows x86 C++17 /O2 /W4 /WX /MT /EHsc /utf-8'
    TestsPassed = $TestsPassed
    TestsFailed = $TestsFailed
    InstallerBytes = (Get-Item -LiteralPath $installerPath).Length
    InstallerSHA256 = (Get-Sha256 $installerPath)
    Verification = $verification
}
[IO.File]::WriteAllText((Join-Path $releaseDir 'build-manifest.json'),
    ($manifest | ConvertTo-Json -Depth 5), (New-Object Text.UTF8Encoding $true))

# --- notes ----------------------------------------------------------------
$notesPath = Join-Path $releaseDir '构建说明.txt'
$notes = @"
版本：$Version Release（本地最新源码构建）
6.4 战斗阶段 3 使用敌军速度，异常阶段与已识别的非战斗场景回到原生等待。
三代共用延时计算，保留 6.4 未选阶段值 80、6.5 和 6.6 未选阶段值 50。
修复重复保存回合提示和仓库选项时的操作数覆盖，完善数值设置与失败回滚。
关闭游戏后运行安装器，选择包含 Ekd5.exe 的游戏目录。保留旧版配置。
离线回归 $TestsPassed 组通过、$TestsFailed 组失败。$device。
"@
[IO.File]::WriteAllText($notesPath, $notes, (New-Object Text.UTF8Encoding $true))

$releaseNotes = Join-Path $repoRoot "更新说明-$Version.md"
if (Test-Path -LiteralPath $releaseNotes) { Copy-Item -LiteralPath $releaseNotes -Destination $releaseDir }
# --- checksums ------------------------------------------------------------
$sums = @()
foreach ($file in (Get-ChildItem -LiteralPath $releaseDir -File | Sort-Object Name)) {
    if ($file.Name -eq 'SHA256SUMS.txt') { continue }
    $sums += ("{0}  {1}" -f (Get-Sha256 $file.FullName), $file.Name)
}
[IO.File]::WriteAllText((Join-Path $releaseDir 'SHA256SUMS.txt'),
    (($sums -join "`r`n") + "`r`n"), (New-Object Text.UTF8Encoding $true))

Write-Output "Release: $releaseDir"
Write-Output ("Installer: {0:N0} bytes  {1}" -f (Get-Item -LiteralPath $installerPath).Length, (Get-Sha256 $installerPath))
