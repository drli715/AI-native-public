param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [Parameter(Mandatory=$true)][string]$PythonExe,
    [string]$CoreDll='build/veloren/core-install/bin/libnative_agent.dll',
    [string]$PolicyDll='build/veloren/npc-policy/veloren_npc.dll',
    [string]$BaselineEvidence='runs/veloren/V00/cycle-001',
    [string]$VisualStudioDirectory=''
)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
$Evidence=(Resolve-Path -LiteralPath $Evidence).Path
if (!(Test-Path (Join-Path $Evidence 'PLAN.md'))) {throw 'Freeze PLAN first'}
if (Test-Path (Join-Path $Evidence 'commands.jsonl')) {throw 'Use fresh evidence'}
$sub=Join-Path $Evidence 'v01-regression'
New-Item -ItemType Directory -Path $sub | Out-Null
Copy-Item (Join-Path $Evidence 'PLAN.md') (Join-Path $sub 'PLAN.md')
& (Join-Path $PSScriptRoot 'verify_bridge.ps1') -Evidence $sub -PythonExe $PythonExe -CoreDll $CoreDll -BaselineEvidence $BaselineEvidence -VisualStudioDirectory $VisualStudioDirectory
if (!$VisualStudioDirectory) {
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $VisualStudioDirectory=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
$vcvars=Join-Path $VisualStudioDirectory 'VC/Auxiliary/Build/vcvars64.bat'
$compilerEnvironment=& $env:ComSpec /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {throw 'vcvars64 failed'}
foreach ($line in $compilerEnvironment) {if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$') {[Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')}}
function Recorded([string]$Name,[string]$Exe,[string[]]$Arguments) {
    $started=[DateTimeOffset]::Now.ToString('o')
    & $Exe @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $Evidence "$Name.log")
    $code=$LASTEXITCODE
    [ordered]@{name=$Name;executable=$Exe;arguments=$Arguments;started_at=$started;finished_at=[DateTimeOffset]::Now.ToString('o');exit_code=$code} | ConvertTo-Json -Compress | Add-Content (Join-Path $Evidence 'commands.jsonl') -Encoding utf8
    if ($code -ne 0) {throw "$Name failed ($code); retain cycle"}
}
$build=Join-Path $repo 'build/veloren/npc-contract'
New-Item -ItemType Directory -Force -Path $build | Out-Null
Recorded 'build-cpp-layout' 'cl.exe' @('/nologo','/std:c++17','/O2','/EHsc','/W4','/WX','/MT',(Join-Path $repo 'adapters/veloren/tests/npc_layout.cpp'),"/Fo$(Join-Path $build 'npc_layout.obj')","/Fe$(Join-Path $build 'npc_layout.exe')")
Recorded 'cpp-layout' (Join-Path $build 'npc_layout.exe') @()
Recorded 'npc-contract' (Join-Path $repo 'build/veloren/bridge-target/x86_64-pc-windows-msvc/debug/examples/npc_probe.exe') @((Resolve-Path -LiteralPath $CoreDll).Path,(Resolve-Path -LiteralPath $PolicyDll).Path)
Recorded 'independent-contract-check' $PythonExe @('tools/veloren/check_v06_contract.py','--evidence',$Evidence)
