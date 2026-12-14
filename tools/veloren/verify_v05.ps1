param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [Parameter(Mandatory=$true)][string]$PythonExe,
    [string]$CoreDll = 'build/veloren/core-install/bin/libnative_agent.dll',
    [string]$BaselineEvidence = 'runs/veloren/V00/cycle-001',
    [string]$WorldBaseline = 'runs/veloren/V00/cycle-003/userdata/singleplayer_worlds/v00-local',
    [string]$VisualStudioDirectory = '',
    [switch]$BuildOnly,
    [switch]$Development,
    [switch]$Prepare
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
$Evidence = (Resolve-Path -LiteralPath $Evidence).Path
if (Test-Path -LiteralPath (Join-Path $Evidence 'commands.jsonl')) {throw 'Use a fresh evidence cycle'}
if (!(Test-Path -LiteralPath (Join-Path $Evidence 'PLAN.md'))) {throw 'Freeze PLAN first'}
if (!(Test-Path -LiteralPath (Join-Path $Evidence 'acceptance-lock.json'))) {
    Copy-Item docs/veloren/TEAMMATE_V05.lock.json (Join-Path $Evidence 'acceptance-lock.json')
    Copy-Item taskpacks/veloren/teammate-v05.json (Join-Path $Evidence 'taskpack.json')
}
$dll = (Resolve-Path -LiteralPath $CoreDll).Path
$baseline = Get-Content -Raw -LiteralPath (Join-Path $BaselineEvidence 'core-artifacts.json') | ConvertFrom-Json
if ((Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.ToLowerInvariant() -ne ($baseline | Where-Object file -eq 'libnative_agent.dll').sha256) {throw 'V00 DLL changed'}
function Recorded([string]$Name,[string]$Exe,[string[]]$Arguments) {
    $started=[DateTimeOffset]::Now.ToString('o')
    & $Exe @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $Evidence "$Name.log")
    $code=$LASTEXITCODE
    [ordered]@{name=$Name;executable=$Exe;arguments=$Arguments;cwd=$PWD.Path;started_at=$started;finished_at=[DateTimeOffset]::Now.ToString('o');exit_code=$code} |
        ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $Evidence 'commands.jsonl') -Encoding utf8
    if ($code -ne 0) {throw "$Name failed ($code); keep this cycle"}
}
Recorded 'prepare-overlay' $PythonExe @('tools/veloren/prepare_v02.py','--task','V05','--evidence',$Evidence)
if (!$VisualStudioDirectory) {
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $VisualStudioDirectory=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
$vcvars=Join-Path $VisualStudioDirectory 'VC/Auxiliary/Build/vcvars64.bat'
$compilerEnvironment=& $env:ComSpec /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {throw 'vcvars64 failed'}
foreach ($line in $compilerEnvironment) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
$env:RUSTUP_HOME=Join-Path $repo 'build/veloren/rustup'
$env:CARGO_HOME=Join-Path $repo 'build/veloren/cargo'
$env:RUSTUP_TOOLCHAIN='nightly-2026-06-13'
$env:CARGO_TARGET_DIR=Join-Path $repo 'build/veloren/target'
$env:VELOREN_ASSETS=Join-Path $repo 'build/veloren/upstream/assets'
$env:VELOREN_USERDATA=Join-Path $Evidence 'userdata'
$gitVersion=& git -C build/veloren/upstream log -1 --format=%h/%ct --abbrev=8
$env:VELOREN_GIT_VERSION="/$gitVersion"
$env:PATH="$(Join-Path $env:CARGO_HOME 'bin');$env:PATH"
$cargo=Join-Path $env:CARGO_HOME 'bin/cargo.exe'
& (Join-Path $PSScriptRoot 'verify_v05_policy.ps1') -Evidence $Evidence -PythonExe $PythonExe -VisualStudioDirectory $VisualStudioDirectory
$policy=(Resolve-Path -LiteralPath 'build/veloren/teammate-policy/veloren_teammate.dll').Path
Recorded 'format-bridge' $cargo @('fmt','--manifest-path',(Join-Path $repo 'adapters/veloren/Cargo.toml'),'--all','--','--check')
Set-Location -LiteralPath (Join-Path $repo 'build/veloren/v05-upstream')
Recorded 'build-real-game' $cargo @('build','--locked','--offline','--target','x86_64-pc-windows-msvc','--jobs','4','-p','veloren-server-cli','--bin','veloren-agent-v05')
$exe=Join-Path $env:CARGO_TARGET_DIR 'x86_64-pc-windows-msvc/debug/veloren-agent-v05.exe'
[ordered]@{game=(Get-FileHash $exe -Algorithm SHA256).Hash.ToLowerInvariant();core=(Get-FileHash $dll -Algorithm SHA256).Hash.ToLowerInvariant();policy=(Get-FileHash $policy -Algorithm SHA256).Hash.ToLowerInvariant();git_version=$env:VELOREN_GIT_VERSION} |
    ConvertTo-Json | Set-Content (Join-Path $Evidence 'artifacts.json') -Encoding utf8
if ($BuildOnly) {Set-Location -LiteralPath $repo; return}
Set-Location -LiteralPath $repo
$runArgs=@('tools/veloren/run_v05.py','--exe',$exe,'--dll',$dll,'--policy',$policy,'--evidence',$Evidence,'--baseline',(Resolve-Path -LiteralPath $WorldBaseline).Path)
if ($Development) {$runArgs+='--development'}
if ($Prepare) {$runArgs+='--prepare'}
Recorded 'paired-game-cases' $PythonExe $runArgs
if ($Prepare) {return}
Recorded 'independent-result-check' $PythonExe @('tools/veloren/check_v05_results.py','--evidence',$Evidence,'--policy',$policy)
if (!$Development) {
    Recorded 'independent-audit-counterexamples' $PythonExe @('tools/veloren/check_v05_audit.py','--evidence',$Evidence)
}
