param([Parameter(Mandatory)][string]$Evidence,[Parameter(Mandatory)][string]$PythonExe,
      [string]$BaselineEvidence='runs/veloren/local-baseline/core-002')
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
$out = (New-Item -ItemType Directory -Path $Evidence -ErrorAction Stop).FullName
$core = 'build/veloren/core-install/bin/libnative_agent.dll'
$expected = Get-Content -Raw -LiteralPath (Join-Path $BaselineEvidence 'core-artifacts.json') | ConvertFrom-Json
if ((Get-FileHash $core).Hash -ne ($expected | Where-Object file -eq 'libnative_agent.dll').sha256) {throw 'Core receipt mismatch'}
# Reproduce the verified Voxygen overlay and add a separately named Cargo binary.
& $PythonExe -B tools/veloren/prepare_v02.py --task V07 --evidence $out *> (Join-Path $out 'prepare.log')
if ($LASTEXITCODE) {throw "Overlay failed. See $out/prepare.log"}
$overlay = (Resolve-Path 'build/veloren/v07-upstream').Path
$assetLink = Join-Path $overlay 'assets'
$assets = (Resolve-Path 'build/veloren/upstream/assets').Path
if (!(Test-Path $assetLink)) {New-Item -ItemType Junction -Path $assetLink -Target $assets | Out-Null}
if ((Get-Item $assetLink).Target -ne $assets) {throw 'Unexpected asset directory'}
$bin = Join-Path $overlay 'server-cli/src/bin'
Copy-Item -LiteralPath 'adapters/veloren/game/v09_main.rs' -Destination (Join-Path $bin 'veloren-agent-v09.rs')
New-Item -ItemType Directory -Force -Path (Join-Path $bin 'stress') | Out-Null
foreach ($name in @('roles.rs','run.rs','admission.rs','readiness.rs')) {
    Copy-Item -LiteralPath "adapters/veloren/game/stress/$name" -Destination (Join-Path $bin "stress/$name")
}
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$compiler = & $env:ComSpec /d /c ('call "' + $vcvars + '" >nul && set')
if ($LASTEXITCODE) {throw 'MSVC setup failed'}
foreach ($line in $compiler) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
$env:RUSTUP_HOME = Join-Path $repo 'build/veloren/rustup'
$env:CARGO_HOME = Join-Path $repo 'build/veloren/cargo'
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-06-13'
$env:CARGO_TARGET_DIR = Join-Path $repo 'build/veloren/target'
$env:VELOREN_ASSETS = $assets
$gitVersion = & git -C build/veloren/upstream log -1 --format=%h/%ct --abbrev=8
$env:VELOREN_GIT_VERSION = "/$gitVersion"
$env:PATH = "$(Join-Path $env:CARGO_HOME 'bin');$(Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin');$(Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja');$(Split-Path $PythonExe);$env:PATH"
Set-Location -LiteralPath $overlay
& (Join-Path $env:CARGO_HOME 'bin/cargo.exe') build --locked --offline --target x86_64-pc-windows-msvc --jobs 4 -p veloren-server-cli --bin veloren-agent-v09 *> (Join-Path $out 'build.log')
if ($LASTEXITCODE) {throw "Build failed. See $out/build.log"}
Set-Location -LiteralPath $repo
$game = Join-Path $env:CARGO_TARGET_DIR 'x86_64-pc-windows-msvc/debug/veloren-agent-v09.exe'
[ordered]@{game=(Get-FileHash $game).Hash;core=(Get-FileHash $core).Hash} |
    ConvertTo-Json | Set-Content -Encoding utf8 -LiteralPath (Join-Path $out 'binaries.json')
