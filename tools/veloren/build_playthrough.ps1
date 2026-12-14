param(
    [string]$Destination = 'build/v11',
    [string]$Javac = 'javac',
    [switch]$PrepareOnly,
    [switch]$Iteration,
    [string]$TargetDirectory
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$base = Join-Path $repo 'build/veloren'
$upstream = Join-Path $base 'upstream'
$commit = 'cd75076cf157d47c97bdf21c5bd7012cc4959dfc'
$dest = (New-Item -ItemType Directory -Force -Path $Destination).FullName
$tree = Join-Path $dest 'upstream'
$source = Join-Path $dest 'candidate/source'
$classes = Join-Path $dest 'route-recovery'
$hostPatch = Join-Path $repo 'tools/veloren/v11-host.patch'

if (!(Test-Path -LiteralPath $tree)) {
    $env:GIT_LFS_SKIP_SMUDGE = '1'
    git -C $upstream worktree add --no-checkout --detach $tree $commit
    if ($LASTEXITCODE) { throw 'Playthrough worktree setup failed' }
    git -C $tree sparse-checkout set --no-cone '/*' '!/assets/'
    if ($LASTEXITCODE) { throw 'Sparse checkout failed' }
    git -C $tree checkout --detach $commit
    if ($LASTEXITCODE) { throw 'Pinned checkout failed' }
    git -C $tree apply --index $hostPatch
    if ($LASTEXITCODE) { throw 'Playthrough host patch failed' }
}
if ((git -C $tree rev-parse HEAD) -ne $commit) { throw 'Pinned checkout mismatch' }
git -C $tree apply --reverse --check --index $hostPatch
if ($LASTEXITCODE) { throw 'Playthrough host patch mismatch' }
git -C $tree diff --exit-code --quiet -- . ':!assets'
if ($LASTEXITCODE) { throw 'Unexpected playthrough worktree changes' }

$assets = Join-Path $upstream 'assets'
$hostAssets = Join-Path $tree 'assets'
if (!(Test-Path -LiteralPath $hostAssets -PathType Container)) {
    try {
        New-Item -ItemType Junction -Path $hostAssets -Target $assets | Out-Null
    } catch [System.ComponentModel.Win32Exception] {
        # Managed Windows workspaces can deny junction creation.
        if ($_.Exception.NativeErrorCode -notin 5, 1314) { throw }
        $assetCopy = Join-Path $tree ('assets-copy-' + [guid]::NewGuid().ToString('N'))
        Copy-Item -LiteralPath $assets -Destination $assetCopy -Recurse
        Move-Item -LiteralPath $assetCopy -Destination $hostAssets
    }
}

$supportTree = 'sdk/teammate/src/support_tree.rs'
$behaviors = @($supportTree, 'sdk/strategy-modules/recorded-route/recorded_route.rs',
    'sdk/strategy-modules/barter-payment/barter_payment.rs', 'sdk/strategy-modules/tests/policy-vectors.txt')
$sourceFiles = git -C $repo ls-files --cached --others --exclude-standard -- adapters/veloren $behaviors
if ($LASTEXITCODE -or ($behaviors | Where-Object { $_ -notin $sourceFiles }) -or !($sourceFiles -like 'adapters/veloren/*')) {
    throw 'Missing V11 adapter or shared behavior sources'
}
foreach ($name in $sourceFiles) {
    $file = Join-Path $source $name
    New-Item -ItemType Directory -Force (Split-Path $file) | Out-Null
    Copy-Item -LiteralPath (Join-Path $repo $name) -Destination $file
}
$java = Join-Path (Split-Path (Get-Command $Javac -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source) 'java.exe'
$tables = 'sdk/strategy-modules/policies'
$selectedPolicies = 'activity-budget','equipment-choice','interaction-readiness','recipe-preparation','recovery-mode','sustained-use','waypoint-pursuit'
& $java (Join-Path $repo 'tools/native/CompileBehaviorPolicies.java') rust (Join-Path $repo $tables) (Join-Path $source "$tables/game_behaviors.rs") @selectedPolicies
if ($LASTEXITCODE) { throw 'Shared behavior policy compilation failed' }
New-Item -ItemType Directory -Force $classes | Out-Null
$module = Join-Path $repo 'sdk/strategy-modules/route-recovery'
& $Javac --release 17 -d $classes (Join-Path $module 'src/main/java/org/ainative/strategy/modules/RouteRecovery.java') (Join-Path $module 'RouteRecoveryBridge.java')
if ($LASTEXITCODE) { throw 'Shared route-recovery compilation failed' }
if ($PrepareOnly) { return }

$env:RUSTUP_HOME = Join-Path $base 'rustup'
$env:CARGO_HOME = Join-Path $base 'cargo'
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-06-13'
if ($TargetDirectory) {
    $env:CARGO_TARGET_DIR = (New-Item -ItemType Directory -Force -Path $TargetDirectory).FullName
} else {
    $env:CARGO_TARGET_DIR = Join-Path $dest $(if ($Iteration) { 'target-iteration' } else { 'target' })
}
if ($Iteration) { $env:CARGO_PROFILE_RELEASE_LTO = 'false' }
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Visual Studio x64 tools are required' }
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$compiler = & $env:ComSpec /d /c ('call "' + $vcvars + '" >nul && set')
if ($LASTEXITCODE) { throw 'MSVC setup failed' }
foreach ($line in $compiler) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}
$cargo = Join-Path $env:CARGO_HOME 'bin/cargo.exe'
Push-Location $tree
try {
    & $cargo build --locked --offline --release --jobs 4 --target x86_64-pc-windows-msvc -p veloren-agent-v11 --bin veloren-agent-v11
    if ($LASTEXITCODE) { throw 'Playthrough host build failed' }
} finally {
    Pop-Location
}
