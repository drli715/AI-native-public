param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [string]$Checkout = 'build/veloren/upstream',
    [ValidateSet('metadata','build')][string]$Stage = 'metadata',
    [string]$CMakeDirectory = '',
    [string]$NinjaDirectory = '',
    [string]$PythonDirectory = '',
    [string]$BaselineEvidence = '',
    [int]$Jobs = 4
)
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repoRoot
$Evidence = (Resolve-Path -LiteralPath $Evidence).Path
$BaselineEvidence = if ($BaselineEvidence) { (Resolve-Path -LiteralPath $BaselineEvidence).Path } else { $Evidence }
$Checkout = (Resolve-Path -LiteralPath $Checkout).Path
$lock = Get-Content -Raw -LiteralPath (Join-Path $repoRoot 'docs/veloren/UPSTREAM.lock.json') | ConvertFrom-Json
$actual = & git -C $Checkout rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $actual -ne $lock.source.commit) { throw 'Upstream commit mismatch' }
$dirty = & git -C $Checkout status --porcelain --untracked-files=no
if ($LASTEXITCODE -ne 0 -or $dirty) { throw 'Upstream tracked files differ from the pinned commit' }
$receipt = Get-Content -Raw -LiteralPath (Join-Path $BaselineEvidence 'source-receipt.json') | ConvertFrom-Json
$cargoLockHash = (Get-FileHash -LiteralPath (Join-Path $Checkout 'Cargo.lock') -Algorithm SHA256).Hash.ToLowerInvariant()
if ($receipt.commit -ne $actual -or $receipt.git_status -or $receipt.missing_assets.Count -or $receipt.unresolved_lfs_pointers.Count -or $cargoLockHash -ne $receipt.cargo_lock_sha256) {
    throw 'Source/resource receipt is missing, failed or does not match this checkout'
}
$env:RUSTUP_HOME = Join-Path $repoRoot 'build/veloren/rustup'
$env:RUSTUP_TOOLCHAIN = (Get-Content -Raw -LiteralPath (Join-Path $Checkout 'rust-toolchain')).Trim()
$env:CARGO_HOME = Join-Path $repoRoot 'build/veloren/cargo'
$env:CARGO_TARGET_DIR = Join-Path $repoRoot 'build/veloren/target'
$env:CARGO_NET_GIT_FETCH_WITH_CLI = 'true'
$env:PATH = "$(Join-Path $env:CARGO_HOME 'bin');$CMakeDirectory;$NinjaDirectory;$PythonDirectory;$env:PATH"
$cargo = Join-Path $env:CARGO_HOME 'bin/cargo.exe'
$rustc = Join-Path $env:CARGO_HOME 'bin/rustc.exe'
Set-Location -LiteralPath $Checkout
function Invoke-Recorded([string]$Name, [string[]]$Arguments, [string]$OutputFile) {
    if (Test-Path -LiteralPath (Join-Path $Evidence "$Name.log")) { throw "Existing evidence for $Name; choose a new evidence directory" }
    $started = [DateTimeOffset]::Now.ToString('o')
    if ($OutputFile) {
        & $cargo @Arguments 1> (Join-Path $Evidence $OutputFile) 2> (Join-Path $Evidence "$Name.log")
    } else {
        & $cargo @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $Evidence "$Name.log")
    }
    $result = $LASTEXITCODE
    [ordered]@{name=$Name; executable=$cargo; arguments=$Arguments; working_directory=$Checkout;
        started_at=$started; finished_at=[DateTimeOffset]::Now.ToString('o'); exit_code=$result} |
        ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $Evidence 'commands.jsonl') -Encoding utf8
    if ($result -ne 0) { throw "$Name failed with exit code $result; see $Evidence" }
}
& $rustc -Vv | Set-Content -LiteralPath (Join-Path $Evidence 'rustc-version.txt') -Encoding utf8
if ($LASTEXITCODE -ne 0) { throw 'Locked rustc unavailable' }
& $cargo -Vv | Set-Content -LiteralPath (Join-Path $Evidence 'cargo-version.txt') -Encoding utf8
if ($LASTEXITCODE -ne 0) { throw 'Locked cargo unavailable' }
if ($Stage -eq 'metadata') {
    Invoke-Recorded 'cargo-metadata' @('metadata','--locked','--format-version','1','--filter-platform','x86_64-pc-windows-msvc') 'cargo-metadata.json'
} else {
    if (!(Test-Path -LiteralPath (Join-Path $BaselineEvidence 'cargo-metadata.json'))) { throw 'Run metadata stage first' }
    Get-Content -Raw -LiteralPath (Join-Path $BaselineEvidence 'cargo-metadata.json') | ConvertFrom-Json | Out-Null
    $buildTools = foreach ($name in @('cmake','ninja','git','python')) {
        $command = Get-Command $name -CommandType Application -ErrorAction Stop | Select-Object -First 1
        [ordered]@{name=$name;path=$command.Source}
    }
    $buildTools | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Evidence 'build-tools.json') -Encoding utf8
    # Explicit packages/binaries, default features, upstream dev profile; no dependency rewriting.
    Invoke-Recorded 'cargo-build' @('build','--locked','--target','x86_64-pc-windows-msvc','--jobs',"$Jobs",'-p','veloren-voxygen','--bin','veloren-voxygen','-p','veloren-server-cli','--bin','veloren-server-cli') ''
}
