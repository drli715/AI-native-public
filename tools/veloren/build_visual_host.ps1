param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [Parameter(Mandatory=$true)][string]$PythonExe,
    [string]$CoreDll='build/veloren/core-install/bin/libnative_agent.dll',
    [string]$BaselineEvidence='runs/veloren/local-baseline/core-002',
    [string]$VisualStudioDirectory=''
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$false
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
$Evidence=(Resolve-Path -LiteralPath $Evidence).Path
$nativeCurl=Join-Path ([Environment]::SystemDirectory) 'curl.exe'
if (!(Test-Path -LiteralPath $nativeCurl)) {throw 'Windows native curl is required; Python is not a game dependency'}
$nativeHttp=[ordered]@{executable=$nativeCurl;sha256=(Get-FileHash -LiteralPath $nativeCurl -Algorithm SHA256).Hash.ToLowerInvariant();version=(& $nativeCurl --version | Select-Object -First 1)}
if (!(Test-Path -LiteralPath (Join-Path $Evidence 'PLAN.md'))) {throw 'Freeze PLAN first'}
if (Test-Path -LiteralPath (Join-Path $Evidence 'host-commands.jsonl')) {throw 'Fresh evidence required'}
$dll=(Resolve-Path -LiteralPath $CoreDll).Path
$receipt=Get-Content -Raw -LiteralPath (Join-Path $BaselineEvidence 'core-artifacts.json') | ConvertFrom-Json
if ((Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.ToLowerInvariant() -ne ($receipt | Where-Object file -eq 'libnative_agent.dll').sha256) {throw 'Local core receipt mismatch'}
Copy-Item -LiteralPath 'docs/veloren/VISION_V07.lock.json' -Destination (Join-Path $Evidence 'acceptance-lock.json')
Copy-Item -LiteralPath 'taskpacks/veloren/gamer-v04.json' -Destination (Join-Path $Evidence 'taskpack.json')
function Recorded([string]$Name,[string]$Exe,[string[]]$Arguments) {
    $started=[DateTimeOffset]::Now.ToString('o')
    & $Exe @Arguments 1> (Join-Path $Evidence "$Name.stdout.log") 2> (Join-Path $Evidence "$Name.stderr.log")
    $code=$LASTEXITCODE
    [ordered]@{name=$Name;executable=$Exe;arguments=$Arguments;cwd=$PWD.Path;started_at=$started;finished_at=[DateTimeOffset]::Now.ToString('o');exit_code=$code} |
        ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $Evidence 'host-commands.jsonl') -Encoding utf8
    if ($code -ne 0) {throw "$Name failed ($code); retain this cycle"}
}
Recorded 'prepare-v07-overlay' $PythonExe @('tools/veloren/prepare_v02.py','--task','V07','--evidence',$Evidence)
$assetLink=Join-Path $repo 'build/veloren/v07-upstream/assets'
$assetRoot=(Resolve-Path -LiteralPath 'build/veloren/upstream/assets').Path
if (!(Test-Path -LiteralPath $assetLink)) {
    New-Item -ItemType Junction -Path $assetLink -Target $assetRoot | Out-Null
}
if ((Get-Item -LiteralPath $assetLink).LinkType -ne 'Junction' -or (Get-Item -LiteralPath $assetLink).Target -ne $assetRoot) {throw 'Unexpected visual overlay asset root'}
if (!$VisualStudioDirectory) {
    $vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    $VisualStudioDirectory=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
$vcvars=Join-Path $VisualStudioDirectory 'VC/Auxiliary/Build/vcvars64.bat'
$compilerEnvironment=& $env:ComSpec /d /c ('call "'+$vcvars+'" >nul && set')
if ($LASTEXITCODE -ne 0) {throw 'MSVC setup failed'}
foreach($line in $compilerEnvironment) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
$env:RUSTUP_HOME=Join-Path $repo 'build/veloren/rustup'
$env:CARGO_HOME=Join-Path $repo 'build/veloren/cargo'
$env:RUSTUP_TOOLCHAIN='nightly-2026-06-13'
$env:CARGO_TARGET_DIR=Join-Path $repo 'build/veloren/target'
$cmake=Join-Path $VisualStudioDirectory 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin'
$ninja=Join-Path $VisualStudioDirectory 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja'
$env:PATH="$(Join-Path $env:CARGO_HOME 'bin');$cmake;$ninja;$(Split-Path $PythonExe);$env:PATH"
$env:VELOREN_ASSETS=Join-Path $repo 'build/veloren/upstream/assets'
$gitVersion=& git -C build/veloren/upstream log -1 --format=%h/%ct --abbrev=8
$env:VELOREN_GIT_VERSION="/$gitVersion"
$policyDir=Join-Path $repo 'build/veloren/gamer-policy'
New-Item -ItemType Directory -Path $policyDir -Force | Out-Null
$policy=Join-Path $policyDir 'veloren_gamer.dll'
Recorded 'v07-gamer-policy' 'cl.exe' @('/nologo','/LD','/std:c++17','/O2','/EHsc','/W4','/WX','/MT',(Join-Path $repo 'sdk/veloren/gamer_visual.cpp'),"/Fo$(Join-Path $policyDir 'gamer.obj')",'/link',"/OUT:$policy","/IMPLIB:$(Join-Path $policyDir 'veloren_gamer.lib')")
Recorded 'policy-contracts' $PythonExe @('tools/veloren/check_v04_policy.py','--policy',$policy,'--out',(Join-Path $Evidence 'policy-contracts.json'))
$nativeLifeTest=Join-Path $Evidence 'native-life-contract.exe'
$rustc=Join-Path $env:RUSTUP_HOME 'toolchains/nightly-2026-06-13-x86_64-pc-windows-msvc/bin/rustc.exe'
Recorded 'native-life-contract-build' $rustc @('--edition=2024','--test',(Join-Path $repo 'adapters/veloren/game/visual/native_life.rs'),'-o',$nativeLifeTest)
Recorded 'native-life-contract' $nativeLifeTest @('--nocapture')
$cargo=Join-Path $env:CARGO_HOME 'bin/cargo.exe'
Set-Location -LiteralPath (Join-Path $repo 'build/veloren/v07-upstream')
Recorded 'build-real-visual-host' $cargo @('build','--locked','--offline','--target','x86_64-pc-windows-msvc','--jobs','4','-p','veloren-server-cli','--bin','veloren-agent-v07')
$game=Join-Path $env:CARGO_TARGET_DIR 'x86_64-pc-windows-msvc/debug/veloren-agent-v07.exe'
[ordered]@{game=(Get-FileHash -LiteralPath $game -Algorithm SHA256).Hash.ToLowerInvariant();policy=(Get-FileHash -LiteralPath $policy -Algorithm SHA256).Hash.ToLowerInvariant();core=(Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.ToLowerInvariant();native_http=$nativeHttp;game_cases=0;real_visual_samples=0} |
    ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Evidence 'host-artifacts.json') -Encoding utf8
