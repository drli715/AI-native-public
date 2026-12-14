param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [string]$VisualStudioDirectory='',
    [string]$PythonExe='',
    [switch]$CliOnly
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$false
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
if (!$PythonExe) {$PythonExe=$env:VV_VISION_HTTP_PYTHON}
if (!$PythonExe) {throw 'Pass -PythonExe for the isolated HTTP helper contracts'}
$env:VV_VISION_HTTP_PYTHON=(Resolve-Path -LiteralPath $PythonExe).Path
$Evidence=(Resolve-Path -LiteralPath $Evidence).Path
if (!(Test-Path -LiteralPath (Join-Path $Evidence 'PLAN.md'))) {throw 'Freeze PLAN first'}
if (Test-Path -LiteralPath (Join-Path $Evidence 'contract-commands.jsonl')) {throw 'Use a fresh cycle'}
if (!$VisualStudioDirectory) {
    $vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    $VisualStudioDirectory=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
$vcvars=Join-Path $VisualStudioDirectory 'VC/Auxiliary/Build/vcvars64.bat'
$compilerEnvironment=& $env:ComSpec /d /c ('call "'+$vcvars+'" >nul && set')
if ($LASTEXITCODE -ne 0) {throw 'MSVC environment failed'}
foreach($line in $compilerEnvironment) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
$env:RUSTUP_HOME=Join-Path $repo 'build/veloren/rustup'
$env:CARGO_HOME=Join-Path $repo 'build/veloren/cargo'
$env:RUSTUP_TOOLCHAIN='nightly-2026-06-13'
$env:CARGO_TARGET_DIR=Join-Path $repo 'build/veloren/vision-contract-target'
$cargo=Join-Path $env:CARGO_HOME 'bin/cargo.exe'
$manifest=Join-Path $repo 'adapters/veloren/vision/Cargo.toml'
function Recorded([string]$Name,[string[]]$Arguments) {
    $started=[DateTimeOffset]::Now.ToString('o')
    & $cargo @Arguments 1> (Join-Path $Evidence "$Name.stdout.log") 2> (Join-Path $Evidence "$Name.stderr.log")
    $code=$LASTEXITCODE
    [ordered]@{name=$Name;executable=$cargo;arguments=$Arguments;cwd=$PWD.Path;started_at=$started;finished_at=[DateTimeOffset]::Now.ToString('o');exit_code=$code} |
        ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $Evidence 'contract-commands.jsonl') -Encoding utf8
    if ($code -ne 0) {throw "$Name failed ($code); keep this cycle"}
}
if (!(Test-Path -LiteralPath 'adapters/veloren/vision/Cargo.lock')) {
    Recorded 'lock-new-perception-package' @('generate-lockfile','--offline','--manifest-path',$manifest)
}
Recorded 'format' @('fmt','--manifest-path',$manifest,'--','--check')
if ($CliOnly) {
    Recorded 'build-parser-cli' @('build','--locked','--offline','--manifest-path',$manifest,'--target','x86_64-pc-windows-msvc','--bin','parse_frames')
    return
}
Recorded 'contracts' @('test','--locked','--offline','--manifest-path',$manifest,'--target','x86_64-pc-windows-msvc','--','--nocapture','--test-threads=1')
Recorded 'build-parser-cli' @('build','--locked','--offline','--manifest-path',$manifest,'--target','x86_64-pc-windows-msvc','--bin','parse_frames')
# This receipt deliberately grants no image/model/game qualification.
[ordered]@{contract_exit_code=0;real_rendered_samples=0;model_requests=0;game_cases=0;v07_passed=$false} |
    ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Evidence 'contract-summary.json') -Encoding utf8
