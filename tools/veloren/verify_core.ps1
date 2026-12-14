param(
    [Parameter(Mandatory=$true)][string]$CMake,
    [Parameter(Mandatory=$true)][string]$Evidence,
    [string]$Build = 'build/veloren/core',
    [string]$Install = 'build/veloren/core-install',
    [int]$Jobs = 4
)
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repoRoot
New-Item -ItemType Directory -Force -Path $Evidence | Out-Null
$Evidence = (Resolve-Path -LiteralPath $Evidence).Path
$env:TEMP = $env:TMP = Join-Path $Evidence 'tmp'
New-Item -ItemType Directory -Force -Path $env:TEMP | Out-Null
$ctest = Join-Path (Split-Path -Parent $CMake) 'ctest.exe'
function Invoke-Recorded([string]$Name, [string]$Exe, [string[]]$Arguments) {
    if (Test-Path -LiteralPath (Join-Path $Evidence "$Name.log")) { throw "Existing evidence for $Name; choose a new evidence directory" }
    $started = [DateTimeOffset]::Now.ToString('o')
    & $Exe @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $Evidence "$Name.log")
    $result = $LASTEXITCODE
    [ordered]@{name=$Name; executable=$Exe; arguments=$Arguments; started_at=$started;
        finished_at=[DateTimeOffset]::Now.ToString('o'); exit_code=$result} |
        ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $Evidence 'commands.jsonl') -Encoding utf8
    if ($result -ne 0) { throw "$Name failed with exit code $result; retained in $Evidence" }
}
Invoke-Recorded 'core-configure' $CMake @('-S','native','-B',$Build,'-G','MinGW Makefiles','-DCMAKE_BUILD_TYPE=Release','-DNA_BUILD_TESTS=ON','-DNA_ENABLE_DIAGNOSTICS=OFF')
Invoke-Recorded 'core-build' $CMake @('--build',$Build,'--parallel',"$Jobs")
Invoke-Recorded 'core-tests' $ctest @('--test-dir',$Build,'--output-on-failure','--output-junit',(Join-Path $Evidence 'core-tests.xml'))
Invoke-Recorded 'core-install' $CMake @('--install',$Build,'--prefix',$Install)
$hostExe = Join-Path $repoRoot "$Install/bin/native_agent_host.exe"
Invoke-Recorded 'core-self-test' $hostExe @('--self-test')
Invoke-Recorded 'core-version' $hostExe @('--call','na_get_version')
Invoke-Recorded 'core-abi' $hostExe @('--call','na_abi_version')
Invoke-Recorded 'core-operations' $hostExe @('--list-operations')
$version = Get-Content -Raw -LiteralPath (Join-Path $Evidence 'core-version.log') | ConvertFrom-Json
$abi = Get-Content -Raw -LiteralPath (Join-Path $Evidence 'core-abi.log') | ConvertFrom-Json
$operations = Get-Content -Raw -LiteralPath (Join-Path $Evidence 'core-operations.log') | ConvertFrom-Json
if ($version.status -ne 0 -or $version.result -ne '0.17.0' -or $abi.status -ne 0 -or $abi.result.major -ne 1 -or $abi.result.minor -ne 15 -or $operations.status -ne 0 -or $operations.result.Count -ne 133) {
    throw 'Installed core version, ABI or operation count differs from the frozen baseline'
}
Get-ChildItem -LiteralPath (Join-Path $repoRoot "$Install/bin") -File |
    ForEach-Object { [ordered]@{file=$_.Name; bytes=$_.Length; sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()} } |
    ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $Evidence 'core-artifacts.json') -Encoding utf8
