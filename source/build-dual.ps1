param([switch]$Tests, [switch]$Publish, [string[]]$TestNames = @(), [string]$BuildDirectory)
$ErrorActionPreference = 'Stop'
$sourceRoot = $PSScriptRoot
$buildRoot = if ($BuildDirectory) { [IO.Path]::GetFullPath($BuildDirectory) } else { Join-Path $sourceRoot 'build' }
$vcvars = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat'
if (!(Test-Path -LiteralPath $vcvars)) { throw 'Visual Studio 2022 x86 toolchain not found.' }
$toolEnvironment = & $env:ComSpec /d /c ('call "{0}" >nul && set' -f $vcvars)
if ($LASTEXITCODE) { throw 'Unable to initialize the x86 toolchain.' }
foreach ($line in $toolEnvironment) {
    $separator = $line.IndexOf('=')
    if ($separator -gt 0) {
        [Environment]::SetEnvironmentVariable($line.Substring(0, $separator), $line.Substring($separator + 1), 'Process')
    }
}
function Invoke-Native([string]$Program, [string[]]$ToolArguments) {
    & $Program @ToolArguments
    if ($LASTEXITCODE) { throw "$Program failed with exit code $LASTEXITCODE" }
}
function Source-Paths([string[]]$Names) {
    @($Names | ForEach-Object { Join-Path $sourceRoot $_ })
}
$compilerOptions = @('/nologo','/O2','/W4','/WX','/MT','/EHsc','/utf-8','/std:c++17','/DUNICODE','/D_UNICODE')
$libraries = @('user32.lib','comctl32.lib','gdi32.lib','winmm.lib','shell32.lib','bcrypt.lib','ole32.lib','oleaut32.lib')
$installSources = @('InstallCommon.cpp','PeImage.cpp','EngineProfile.cpp','EngineLayout.cpp','RPresentationLayout.cpp','SPresentationLayout.cpp')
$featureSources = @('Guide.cpp','ScenarioScript.cpp','Features.cpp','FeatureUi.cpp','BattleRuntime.cpp','BattleInfo.cpp','SaveEnhancer.cpp','SaveTransactions.cpp','ScenarioLifecycle.cpp','BattleRosterRuntime.cpp','BattleStats.cpp','BattleStatsPersistence.cpp','StatsDiagnostics.cpp','AnimationRuntime.cpp','RPresentation.cpp','SPresentation.cpp','NoticePresentation.cpp','PresentationDiagnostics.cpp')
$runtimeSources = @('Proxy.cpp','ProtectedRuntime.cpp','Engine.cpp','HangWatchdog.cpp','Legacy64.cpp','LegacySwitches.cpp') + $installSources + @('Ui.cpp') + $featureSources
$commonRoot = Join-Path $buildRoot 'common'
New-Item -ItemType Directory -Force -Path $commonRoot | Out-Null
Push-Location $commonRoot
try {
    Invoke-Native 'cl.exe' ($compilerOptions + (Source-Paths (@('UninstallWorker.cpp') + $installSources)) + @('/Fe:UninstallWorker.exe','/link','/SUBSYSTEM:WINDOWS') + $libraries)
    Invoke-Native 'cl.exe' ($compilerOptions + @('/LD') + (Source-Paths @('GearNtKe.cpp')) + @('/Fe:GearNtKe.dll','/link','/BASE:0x64000000','/DYNAMICBASE',('/DEF:' + (Join-Path $sourceRoot 'GearNtKe.def'))) + $libraries)
} finally { Pop-Location }

foreach ($generation in @('64','65','66')) {
    $targetRoot = Join-Path $buildRoot $generation
    New-Item -ItemType Directory -Force -Path $targetRoot | Out-Null
    foreach ($resource in @('Ui.rc','UiIds.h','ResourceIds.h','FeatureSelection.rc','Doro-white.ico','TableControls.manifest','Version.h','Version.rc')) {
        Copy-Item -LiteralPath (Join-Path $sourceRoot $resource) -Destination $targetRoot -Force
    }
    Copy-Item -LiteralPath (Join-Path $commonRoot 'UninstallWorker.exe') -Destination $targetRoot -Force
    Copy-Item -LiteralPath (Join-Path $commonRoot 'GearNtKe.dll') -Destination $targetRoot -Force
    $generationOptions = @('/DCCZ_ENGINE' + $generation)
    Push-Location $targetRoot
    try {
        Invoke-Native 'rc.exe' @('/nologo','/fo','Ui.res','Ui.rc')
        Invoke-Native 'cl.exe' ($compilerOptions + $generationOptions + @('/LD') + (Source-Paths $runtimeSources) + @('Ui.res','/Fe:Koeicda.dll','/link','/BASE:0x63000000','/DYNAMICBASE','/MAP:Koeicda.map') + $libraries)
        if ($Tests) {
            $testSets = @(
                @{Name='PeImageTests'; Files=@('PeImageTests.cpp','PeImage.cpp')},
                @{Name='EngineTests'; Files=@('Engine.cpp','Legacy64.cpp','LegacySwitches.cpp','PeImage.cpp','EngineLayout.cpp','RPresentationLayout.cpp','SPresentationLayout.cpp','Features.cpp','EngineTests.cpp')},
                @{Name='LayoutTests'; Files=@('Engine.cpp','Legacy64.cpp','LegacySwitches.cpp','PeImage.cpp','EngineLayout.cpp','RPresentationLayout.cpp','SPresentationLayout.cpp','Features.cpp','LayoutTests.cpp')},
                @{Name='Legacy64Tests'; Files=@('Engine.cpp','Legacy64.cpp','LegacySwitches.cpp','PeImage.cpp','EngineLayout.cpp','RPresentationLayout.cpp','SPresentationLayout.cpp','Features.cpp','Legacy64Tests.cpp')},
                @{Name='LegacySwitchTests'; Files=@('Engine.cpp','Legacy64.cpp','LegacySwitches.cpp','PeImage.cpp','EngineLayout.cpp','RPresentationLayout.cpp','SPresentationLayout.cpp','Features.cpp','LegacySwitchTests.cpp')},
                @{Name='EngineProfileTests'; Files=@('EngineProfileTests.cpp','PeImage.cpp','EngineProfile.cpp','EngineLayout.cpp','RPresentationLayout.cpp','SPresentationLayout.cpp')},
                @{Name='ConfigTests'; Files=@('ConfigTests.cpp','ProtectedRuntime.cpp') + $installSources + $featureSources; Resource=$true},
                @{Name='ProtectedRuntimeTests'; Files=@('ProtectedRuntimeTests.cpp','ProtectedRuntime.cpp')},
                @{Name='RuntimeStartupTests'; Files=@('RuntimeStartupTests.cpp')},
                @{Name='InstallerTests'; Files=@('InstallerTests.cpp') + $installSources},
                @{Name='InstallerProfileTests'; Files=@('InstallerProfileTests.cpp') + $installSources},
                @{Name='UninstallWorkerCompatibilityTests'; Files=@('UninstallWorkerCompatibilityTests.cpp') + $installSources},
                @{Name='IconResourceTests'; Files=@('IconResourceTests.cpp')},
                @{Name='UiIconTests'; Files=@('UiIconTests.cpp','Ui.cpp'); Resource=$true},
                @{Name='GuideTests'; Files=@('Guide.cpp','BattleRuntime.cpp','GuideTests.cpp'); Resource=$true},
                @{Name='GuideBookFileTests'; Files=@('Guide.cpp','BattleRuntime.cpp','GuideBookFileTests.cpp'); Resource=$true},
                @{Name='GuideWindowTests'; Files=@('Guide.cpp','BattleRuntime.cpp','GuideWindowTests.cpp'); Resource=$true},
                @{Name='GuideWindowHarness'; Files=@('GuideWindowHarness.cpp')},
                @{Name='BattleRuntimeTests'; Files=@('BattleRuntimeTests.cpp','BattleRuntime.cpp')},
                @{Name='BattleStatsTests'; Files=@('BattleStatsTests.cpp','BattleStats.cpp','BattleRuntime.cpp','StatsDiagnostics.cpp')},
                @{Name='BattleStatsPersistenceTests'; Files=@('BattleStatsPersistenceTests.cpp','BattleStatsPersistence.cpp') + $installSources},
                @{Name='BattleStatsExportTests'; Files=@('BattleStatsExportTests.cpp','BattleStats.cpp','BattleRuntime.cpp','StatsDiagnostics.cpp') + $installSources},
                @{Name='BattleInfoTests'; Files=@('BattleInfoTests.cpp','BattleInfo.cpp'); Resource=$true},
                @{Name='StatsDiagnosticsTests'; Files=@('StatsDiagnosticsTests.cpp','StatsDiagnostics.cpp','BattleStats.cpp','BattleRuntime.cpp') + $installSources},
                @{Name='ScenarioLifecycleTests'; Files=@('ScenarioLifecycleTests.cpp','ScenarioLifecycle.cpp')},
                @{Name='BattleRosterRuntimeTests'; Files=@('BattleRosterRuntimeTests.cpp','BattleRosterRuntime.cpp','BattleRuntime.cpp')},
                @{Name='SaveTransactionsTests'; Files=@('SaveTransactionsTests.cpp','SaveTransactions.cpp','BattleStats.cpp','BattleStatsPersistence.cpp','BattleRuntime.cpp','StatsDiagnostics.cpp') + $installSources},
                @{Name='SaveEnhancerTests'; Files=@('SaveEnhancerTests.cpp','SaveEnhancer.cpp','SaveTransactions.cpp','ScenarioLifecycle.cpp','BattleStats.cpp','BattleStatsPersistence.cpp','BattleRuntime.cpp','StatsDiagnostics.cpp','Guide.cpp','Features.cpp') + $installSources; Resource=$true},
                @{Name='AudioExportTests'; Files=@('AudioExportTests.cpp')},
                @{Name='GearTests'; Files=@('GearTests.cpp')},
                @{Name='MenuUninstallHarness'; Files=@('MenuUninstallHarness.cpp')},
                @{Name='InstallerLocationHarness'; Files=@('InstallerLocationHarness.cpp')}
            )
            foreach ($test in $testSets) {
                if ($TestNames.Count -and $test.Name -notin $TestNames) { continue }
                # Guide and the statistics model share the EEX decoder. Keep
                # every standalone harness linked to the production parser.
                if ('ScenarioScript.cpp' -notin $test.Files -and
                    ('Guide.cpp' -in $test.Files -or 'BattleStats.cpp' -in $test.Files)) {
                    $test.Files += 'ScenarioScript.cpp'
                }
                $testArguments = $compilerOptions + $generationOptions + @('/DXA66_TEST','/WX') + (Source-Paths $test.Files)
                if ($test.Resource) { $testArguments += 'Ui.res' }
                Invoke-Native 'cl.exe' ($testArguments + @(('/Fe:' + $test.Name + '.exe'),'/link') + $libraries)
            }
        }
    } finally { Pop-Location }
}
$packageRoot = Join-Path $buildRoot 'package'
New-Item -ItemType Directory -Force -Path $packageRoot | Out-Null
foreach ($resource in @('Installer.rc','ResourceIds.h','FeatureSelection.rc','Doro-white.ico','pl_06.ini','features.ini','Version.h','Version.rc')) {
    Copy-Item -LiteralPath (Join-Path $sourceRoot $resource) -Destination $packageRoot -Force
}
Copy-Item -LiteralPath (Join-Path $buildRoot '65\Koeicda.dll') -Destination (Join-Path $packageRoot 'Koeicda65.dll') -Force
Copy-Item -LiteralPath (Join-Path $buildRoot '64\Koeicda.dll') -Destination (Join-Path $packageRoot 'Koeicda64.dll') -Force
Copy-Item -LiteralPath (Join-Path $buildRoot '66\Koeicda.dll') -Destination $packageRoot -Force
Copy-Item -LiteralPath (Join-Path $commonRoot 'GearNtKe.dll') -Destination $packageRoot -Force
Push-Location $packageRoot
try {
    Invoke-Native 'rc.exe' @('/nologo','/fo','Installer.res','Installer.rc')
    Invoke-Native 'cl.exe' ($compilerOptions + (Source-Paths (@('Installer.cpp') + $installSources)) + @('Installer.res','/Fe:加速补丁安装器.exe','/link','/SUBSYSTEM:WINDOWS') + $libraries)
} finally { Pop-Location }
if ($Publish) {
    $releaseRoot = Join-Path (Split-Path (Split-Path $sourceRoot -Parent) -Parent) '加速补丁'
    New-Item -ItemType Directory -Force -Path $releaseRoot | Out-Null
    Copy-Item -LiteralPath (Join-Path $packageRoot '加速补丁安装器.exe') -Destination $releaseRoot -Force
    Write-Output "Published: $releaseRoot"
}
Write-Output "Build complete: $packageRoot"
