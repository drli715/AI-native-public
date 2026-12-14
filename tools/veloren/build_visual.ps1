param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [string]$Checkout='build/veloren/upstream',
    [string]$SourceBaseline='runs/veloren/V05/cycle-005-download/source-baseline',
    [string]$PythonExe='',
    [string]$VisualStudioDirectory=''
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$false
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
$Evidence=(Resolve-Path -LiteralPath $Evidence).Path
if (!(Test-Path -LiteralPath (Join-Path $Evidence 'PLAN.md'))) {throw 'Freeze PLAN first'}
if (Test-Path -LiteralPath (Join-Path $Evidence 'visual-build-commands.jsonl')) {throw 'Use a fresh evidence cycle'}
$Checkout=(Resolve-Path -LiteralPath $Checkout).Path
$sourceReceipt=Get-Content -Raw -LiteralPath (Join-Path $SourceBaseline 'source-receipt.json') | ConvertFrom-Json
$buildLock=Get-Content -Raw -LiteralPath 'docs/veloren/BUILD_V00.lock.json' | ConvertFrom-Json
$commit=& git -C $Checkout rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $commit -ne $buildLock.source_commit -or $sourceReceipt.commit -ne $commit) {throw 'Pinned source mismatch'}
$dirty=& git -C $Checkout status --porcelain --untracked-files=no
if ($LASTEXITCODE -ne 0 -or $dirty) {throw 'Pinned upstream is dirty'}
if ($sourceReceipt.missing_assets.Count -or $sourceReceipt.unresolved_lfs_pointers.Count) {throw 'Resource baseline failed'}
$lockHash=(Get-FileHash -LiteralPath (Join-Path $Checkout 'Cargo.lock') -Algorithm SHA256).Hash.ToLowerInvariant()
if ($lockHash -ne $buildLock.cargo_lock_sha256 -or $lockHash -ne $sourceReceipt.cargo_lock_sha256) {throw 'Cargo.lock changed'}
if (!$VisualStudioDirectory) {
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $VisualStudioDirectory=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
$vcvars=Join-Path $VisualStudioDirectory 'VC/Auxiliary/Build/vcvars64.bat'
$compilerEnvironment=& $env:ComSpec /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {throw 'MSVC environment setup failed'}
foreach($line in $compilerEnvironment) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
$cmakeDir=Join-Path $VisualStudioDirectory 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin'
$ninjaDir=Join-Path $VisualStudioDirectory 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja'
if (!$PythonExe) {throw 'Pass a real Python executable; no WindowsApps alias'}
$PythonExe=(Resolve-Path -LiteralPath $PythonExe).Path
$env:RUSTUP_HOME=Join-Path $repo 'build/veloren/rustup'
$env:CARGO_HOME=Join-Path $repo 'build/veloren/cargo'
$env:RUSTUP_TOOLCHAIN='nightly-2026-06-13'
$env:CARGO_TARGET_DIR=Join-Path $repo 'build/veloren/target'
$env:VELOREN_ASSETS=Join-Path $Checkout 'assets'
$env:PATH="$(Join-Path $env:CARGO_HOME 'bin');$cmakeDir;$ninjaDir;$(Split-Path $PythonExe);$env:PATH"
$tools=foreach($name in 'cl','cmake','ninja','git','python') {
    $command=Get-Command $name -CommandType Application -ErrorAction Stop | Select-Object -First 1
    [ordered]@{name=$name;path=$command.Source}
}
$tools | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Evidence 'visual-build-tools.json') -Encoding utf8
$cargo=Join-Path $env:CARGO_HOME 'bin/cargo.exe'
function Recorded([string]$Name,[string[]]$Arguments) {
    $started=[DateTimeOffset]::Now.ToString('o')
    & $cargo @Arguments 1> (Join-Path $Evidence "$Name.stdout.log") 2> (Join-Path $Evidence "$Name.stderr.log")
    $code=$LASTEXITCODE
    [ordered]@{name=$Name;executable=$cargo;arguments=$Arguments;cwd=$PWD.Path;started_at=$started;finished_at=[DateTimeOffset]::Now.ToString('o');exit_code=$code} |
        ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $Evidence 'visual-build-commands.jsonl') -Encoding utf8
    if ($code -ne 0) {throw "$Name failed ($code); preserve this cycle"}
}
Set-Location -LiteralPath $Checkout
Recorded 'locked-toolchain' @('-Vv')
Recorded 'offline-metadata' @('metadata','--locked','--offline','--format-version','1','--filter-platform','x86_64-pc-windows-msvc')
Recorded 'rendered-game-build' @('build','--locked','--offline','--target','x86_64-pc-windows-msvc','--jobs','4','-p','veloren-voxygen','--bin','veloren-voxygen','-p','veloren-server-cli','--bin','veloren-server-cli')
$artifacts=foreach($name in 'veloren-voxygen.exe','veloren-server-cli.exe') {
    $path=Join-Path $env:CARGO_TARGET_DIR "x86_64-pc-windows-msvc/debug/$name"
    [ordered]@{file=$name;sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()}
}
$artifacts | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Evidence 'visual-build-artifacts.json') -Encoding utf8
