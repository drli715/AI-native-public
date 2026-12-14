param([Parameter(Mandatory)][string]$Destination)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$base = Join-Path $repo 'build/veloren'
$dest = (New-Item -ItemType Directory -Path $Destination -ErrorAction Stop).FullName
$tree = Join-Path $dest 'upstream'
$env:GIT_LFS_SKIP_SMUDGE = '1'
$upstream = Join-Path $base 'upstream'
git -C $upstream worktree add --no-checkout --detach $tree cd75076cf157d47c97bdf21c5bd7012cc4959dfc
if ($LASTEXITCODE) {throw 'Independent checkout failed'}
git -C $tree sparse-checkout set --no-cone '/*' '!/assets/'
if ($LASTEXITCODE) {throw 'Sparse checkout failed'}
git -C $tree checkout --detach cd75076cf157d47c97bdf21c5bd7012cc4959dfc
if ($LASTEXITCODE) {throw 'Checkout failed'}
git -C $tree apply --index (Join-Path $repo 'tools/veloren/v09-host.patch')
if ($LASTEXITCODE) {throw 'Host patch failed'}
if ((git -C $tree write-tree) -ne '707659f7025c4213e41abc57e252300bae7fa429') {throw 'Host tree mismatch'}
New-Item -ItemType Junction -Path (Join-Path $tree 'assets') -Target (Join-Path $upstream 'assets') | Out-Null
$source = Join-Path $dest 'candidate/source'
$adapterFiles = git -C $repo ls-files -- adapters/veloren
if ($LASTEXITCODE -or !$adapterFiles) {throw 'Missing adapter sources'}
foreach ($name in $adapterFiles) {
    $file = Join-Path $source $name
    New-Item -ItemType Directory -Force (Split-Path $file) | Out-Null
    Copy-Item -LiteralPath (Join-Path $repo $name) -Destination $file
}
$env:RUSTUP_HOME = Join-Path $base 'rustup'
$env:CARGO_HOME = Join-Path $base 'cargo'
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-06-13'
$env:CARGO_TARGET_DIR = Join-Path $dest 'target'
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
$env:PATH = "$(Join-Path $env:CARGO_HOME 'bin');$(Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin');$(Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja');$env:PATH"
Push-Location $tree
try {
    cargo build --locked --offline --release --target x86_64-pc-windows-msvc -p veloren-agent-v09 --bin veloren-agent-v09
    if ($LASTEXITCODE) {throw 'Cargo release build failed'}
} finally {Pop-Location}
