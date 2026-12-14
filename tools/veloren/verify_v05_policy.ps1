param(
    [Parameter(Mandatory=$true)][string]$Evidence,
    [Parameter(Mandatory=$true)][string]$PythonExe,
    [string]$VisualStudioDirectory = '',
    [string]$Build = 'build/veloren/teammate-policy'
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$false
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location -LiteralPath $repo
$Evidence=(Resolve-Path -LiteralPath $Evidence).Path
if (!(Test-Path (Join-Path $Evidence 'PLAN.md'))) {throw 'Freeze PLAN.md first'}
if (Test-Path (Join-Path $Evidence 'policy-commands.jsonl')) {throw 'Use fresh evidence'}
Copy-Item docs/veloren/TEAMMATE_V05.lock.json (Join-Path $Evidence 'policy-acceptance-lock.json')
Copy-Item taskpacks/veloren/teammate-v05.json (Join-Path $Evidence 'policy-taskpack.json')
if (!$VisualStudioDirectory) {
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $VisualStudioDirectory=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
$vcvars=Join-Path $VisualStudioDirectory 'VC/Auxiliary/Build/vcvars64.bat'
$compilerEnvironment=& $env:ComSpec /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {throw 'vcvars64 failed'}
foreach($line in $compilerEnvironment){
    if($line -match '^(PATH|INCLUDE|LIB|LIBPATH|VCToolsInstallDir|WindowsSdkDir|WindowsSDKVersion)=(.*)$'){
        [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
    }
}
New-Item -ItemType Directory -Force -Path $Build | Out-Null
$Build=(Resolve-Path -LiteralPath $Build).Path
function Recorded([string]$Name,[string]$Exe,[string[]]$Arguments){
    $started=[DateTimeOffset]::Now.ToString('o')
    & $Exe @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $Evidence "$Name.log")
    $code=$LASTEXITCODE
    [ordered]@{name=$Name;executable=$Exe;arguments=$Arguments;cwd=$PWD.Path;started_at=$started;finished_at=[DateTimeOffset]::Now.ToString('o');exit_code=$code} |
        ConvertTo-Json -Compress | Add-Content (Join-Path $Evidence 'policy-commands.jsonl') -Encoding utf8
    if($code -ne 0){throw "$Name failed ($code); retain this cycle"}
}
$dll=Join-Path $Build 'veloren_teammate.dll'
Recorded 'build-teammate-policy' 'cl.exe' @('/nologo','/LD','/std:c++17','/O2','/EHsc','/W4','/WX','/MT',(Join-Path $repo 'sdk/veloren/teammate.cpp'),"/Fo$(Join-Path $Build 'teammate.obj')",'/link',"/OUT:$dll","/IMPLIB:$(Join-Path $Build 'veloren_teammate.lib')")
Recorded 'check-teammate-policy' $PythonExe @('tools/veloren/check_v05_policy.py','--policy',$dll,'--out',(Join-Path $Evidence 'policy-results.json'))
Get-Item sdk/veloren/teammate.h,sdk/veloren/teammate.cpp,tools/veloren/check_v05_policy.py,tools/veloren/verify_v05_policy.ps1 |
    ForEach-Object {[ordered]@{path=$_.FullName;sha256=(Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}} |
    ConvertTo-Json | Set-Content (Join-Path $Evidence 'policy-sources.json') -Encoding utf8
