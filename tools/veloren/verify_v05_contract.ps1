param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [Parameter(Mandatory=$true)][string]$PythonExe,
    [string]$CoreDll='build/veloren/core-install/bin/libnative_agent.dll',
    [Parameter(Mandatory=$true)][string]$BaselineEvidence,
    [string]$VisualStudioDirectory=''
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$false
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
$Evidence=(Resolve-Path -LiteralPath $Evidence).Path
if(!(Test-Path (Join-Path $Evidence 'PLAN.md'))){throw 'Freeze PLAN.md first'}
if(Test-Path (Join-Path $Evidence 'contract-summary.json')){throw 'Use fresh evidence'}
foreach($sub in @('policy','v01-regression')){
    $path=Join-Path $Evidence $sub
    if(Test-Path $path){throw "Existing evidence $sub"}
    New-Item -ItemType Directory -Path $path | Out-Null
    Copy-Item (Join-Path $Evidence 'PLAN.md') (Join-Path $path 'PLAN.md')
}
& (Join-Path $PSScriptRoot 'verify_v05_policy.ps1') -Evidence (Join-Path $Evidence 'policy') -PythonExe $PythonExe -VisualStudioDirectory $VisualStudioDirectory
& (Join-Path $PSScriptRoot 'verify_bridge.ps1') -Evidence (Join-Path $Evidence 'v01-regression') -PythonExe $PythonExe -CoreDll $CoreDll -BaselineEvidence $BaselineEvidence -VisualStudioDirectory $VisualStudioDirectory
$dll=(Resolve-Path -LiteralPath $CoreDll).Path
$policy=(Resolve-Path -LiteralPath 'build/veloren/teammate-policy/veloren_teammate.dll').Path
$probe=Join-Path $repo 'build/veloren/bridge-target/x86_64-pc-windows-msvc/debug/examples/teammate_probe.exe'
$started=[DateTimeOffset]::Now.ToString('o')
& $probe $dll $policy 2>&1 | Tee-Object -FilePath (Join-Path $Evidence 'teammate-contract.log')
$code=$LASTEXITCODE
[ordered]@{executable=$probe;arguments=@($dll,$policy);started_at=$started;finished_at=[DateTimeOffset]::Now.ToString('o');exit_code=$code} |
    ConvertTo-Json | Set-Content (Join-Path $Evidence 'contract-command.json') -Encoding utf8
if($code -ne 0){throw "Teammate contract probe failed ($code)"}
$p=Get-Content -Raw (Join-Path $Evidence 'policy/policy-results.json') | ConvertFrom-Json
$b=Get-Content -Raw (Join-Path $Evidence 'v01-regression/boundary-results.json') | ConvertFrom-Json
if($p.status -ne 'passed' -or !$b.passed){throw 'Required subtask failed'}
[ordered]@{schema='veloren-v05-contract-summary-v1';contract_status='passed';v05_status='not_qualified';
    policy_checks=$p.checks.Count;layout_rows=$b.layout_rows;called_core_symbols=$b.called_symbols.Count;
    core_sha256=(Get-FileHash $dll -Algorithm SHA256).Hash.ToLowerInvariant();policy_sha256=$p.policy_sha256;
    game_cases=0;native_response_samples=0;scope='Actual C++ DLL, Rust application ABI and real core contract fixture. No real Veloren game qualification.'} |
    ConvertTo-Json | Set-Content (Join-Path $Evidence 'contract-summary.json') -Encoding utf8
