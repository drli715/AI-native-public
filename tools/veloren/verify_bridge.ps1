param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [Parameter(Mandatory=$true)][string]$PythonExe,
    [string]$CoreDll = 'build/veloren/core-install/bin/libnative_agent.dll',
    [string]$BaselineEvidence = 'runs/veloren/V00/cycle-001',
    [string]$VisualStudioDirectory = ''
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repoRoot
New-Item -ItemType Directory -Force -Path $Evidence | Out-Null
$Evidence = (Resolve-Path -LiteralPath $Evidence).Path
if ((Test-Path -LiteralPath (Join-Path $Evidence 'commands.jsonl')) -or
    (Test-Path -LiteralPath (Join-Path $Evidence 'acceptance-lock.json'))) { throw 'Choose a new evidence cycle; existing commands are immutable' }
$CoreDll = (Resolve-Path -LiteralPath $CoreDll).Path
$PythonExe = (Resolve-Path -LiteralPath $PythonExe).Path
$baseline = Get-Content -Raw -LiteralPath (Join-Path $BaselineEvidence 'core-artifacts.json') | ConvertFrom-Json
$baselineHash = ($baseline | Where-Object file -eq 'libnative_agent.dll').sha256
$dllHash = (Get-FileHash -LiteralPath $CoreDll -Algorithm SHA256).Hash.ToLowerInvariant()
if (!$baselineHash -or $dllHash -ne $baselineHash) { throw 'V01 must use the same DLL as the successful V00 build' }
Get-Content -Raw -LiteralPath (Join-Path $repoRoot 'docs/veloren/BRIDGE_V01.lock.json') |
    Set-Content -LiteralPath (Join-Path $Evidence 'acceptance-lock.json') -Encoding utf8
[ordered]@{dll=$CoreDll; sha256=$dllHash; baseline=$BaselineEvidence; external_models=$false;
    source_commit=(& git rev-parse HEAD); branch=(& git branch --show-current)} |
    ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Evidence 'baseline.json') -Encoding utf8
function Invoke-Recorded([string]$Name, [string]$Exe, [string[]]$Arguments, [string]$OutputFile = '') {
    $log = Join-Path $Evidence "$Name.log"
    if (Test-Path -LiteralPath $log) { throw "Existing evidence: $Name" }
    $started = [DateTimeOffset]::Now.ToString('o')
    if ($OutputFile) {
        & $Exe @Arguments 1> (Join-Path $Evidence $OutputFile) 2> $log
    } else {
        & $Exe @Arguments 2>&1 | Tee-Object -FilePath $log
    }
    $result = $LASTEXITCODE
    [ordered]@{name=$Name; executable=$Exe; arguments=$Arguments; working_directory=$PWD.Path;
        started_at=$started; finished_at=[DateTimeOffset]::Now.ToString('o'); exit_code=$result} |
        ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $Evidence 'commands.jsonl') -Encoding utf8
    if ($result -ne 0) { throw "$Name failed ($result); preserve this cycle and use a new one after fixing" }
}
Invoke-Recorded 'generated-source-check' $PythonExe @('tools/veloren/generate_bridge.py','--check')
if (!$VisualStudioDirectory) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $VisualStudioDirectory = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
$vcvars = Join-Path $VisualStudioDirectory 'VC/Auxiliary/Build/vcvars64.bat'
if (!(Test-Path -LiteralPath $vcvars)) { throw 'MSVC x64 build environment unavailable' }
# Import only the compiler-related environment, never record all environment
# variables (they may contain private credentials).
$compilerEnvironment = & $env:ComSpec /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'vcvars64 failed' }
foreach ($line in $compilerEnvironment) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}
$cl = (Get-Command cl.exe -CommandType Application -ErrorAction Stop).Source
$env:RUSTUP_HOME = Join-Path $repoRoot 'build/veloren/rustup'
$env:CARGO_HOME = Join-Path $repoRoot 'build/veloren/cargo'
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-06-13'
$env:CARGO_TARGET_DIR = Join-Path $repoRoot 'build/veloren/bridge-target'
$env:PATH = "$(Join-Path $env:CARGO_HOME 'bin');$env:PATH"
$cargo = Join-Path $env:CARGO_HOME 'bin/cargo.exe'
$env:V01_CORE_DLL = $CoreDll
$probeDirectory = Join-Path $Evidence 'probes'
New-Item -ItemType Directory -Path $probeDirectory | Out-Null
$include = Join-Path $repoRoot 'native/include'
Invoke-Recorded 'msvc-layout-build' $cl @('/nologo','/EHsc','/std:c++17',"/I$include",'adapters/veloren/tests/layout_probe.cpp',"/Fe:$probeDirectory/layout-probe.exe","/Fo:$probeDirectory/layout-probe.obj")
Invoke-Recorded 'msvc-layout' (Join-Path $probeDirectory 'layout-probe.exe') @() 'msvc-layout.tsv'
foreach ($fixture in @('bad-abi','bad-core','missing')) {
    $define = switch ($fixture) { 'bad-abi' {'/DFIXTURE_ABI_MAJOR=99'} 'bad-core' {'/DFIXTURE_BAD_CORE=1'} 'missing' {'/DFIXTURE_ABI_MAJOR=1'} }
    $fixtureDll = Join-Path $probeDirectory "$fixture.dll"
    Invoke-Recorded "fixture-$fixture-build" $cl @('/nologo','/EHsc','/LD',$define,'adapters/veloren/tests/version_fixture.cpp',"/Fe:$fixtureDll","/Fo:$probeDirectory/$fixture.obj",'/link',"/IMPLIB:$probeDirectory/$fixture.lib")
    $variable = switch ($fixture) { 'bad-abi' {'V01_BAD_ABI_DLL'} 'bad-core' {'V01_BAD_CORE_DLL'} 'missing' {'V01_MISSING_DLL'} }
    [Environment]::SetEnvironmentVariable($variable, $fixtureDll, 'Process')
}
Invoke-Recorded 'rust-version' (Join-Path $env:CARGO_HOME 'bin/rustc.exe') @('-Vv')
$manifest = Join-Path $repoRoot 'adapters/veloren/Cargo.toml'
Invoke-Recorded 'cargo-build' $cargo @('build','--manifest-path',$manifest,'--locked','--offline','--target','x86_64-pc-windows-msvc','--all-targets')
Invoke-Recorded 'cargo-format' $cargo @('fmt','--manifest-path',$manifest,'--all','--','--check')
Invoke-Recorded 'cargo-tests' $cargo @('test','--manifest-path',$manifest,'--locked','--offline','--target','x86_64-pc-windows-msvc','--','--nocapture','--test-threads=1')
Invoke-Recorded 'public-api-probe' (Join-Path $env:CARGO_TARGET_DIR 'x86_64-pc-windows-msvc/debug/examples/probe.exe') @($CoreDll)
Invoke-Recorded 'rust-layout' (Join-Path $env:CARGO_TARGET_DIR 'x86_64-pc-windows-msvc/debug/examples/layout.exe') @() 'rust-layout.tsv'
Invoke-Recorded 'boundary-results' $PythonExe @('tools/veloren/check_bridge_results.py','--evidence',$Evidence)
$files = @('native/abi/c-abi-v1.15.json','docs/veloren/BRIDGE_V01.lock.json') +
    @(Get-ChildItem -LiteralPath 'native/include/native_agent','adapters/veloren','tools/veloren' -File -Recurse | Where-Object { $_.FullName -notmatch '[\\/](target|__pycache__)[\\/]' } | ForEach-Object FullName)
$files | ForEach-Object { [ordered]@{file=$_.Replace("$repoRoot\",'');sha256=(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant()} } |
    ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $Evidence 'source-hashes.json') -Encoding utf8
Write-Output "V01 boundary verification passed. Evidence: $Evidence"
