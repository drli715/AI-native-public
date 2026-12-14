param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$cpuInfo = Get-ItemProperty -LiteralPath 'HKLM:\HARDWARE\DESCRIPTION\System\CentralProcessor\0'
$osInfo = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$gpuInfo = @(Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Control\Video\*\0000' -ErrorAction SilentlyContinue | Where-Object DriverDesc | ForEach-Object { @{name=$_.DriverDesc;driver=$_.DriverVersion} })
$candidatePaths = @{
    gcc='D:\msys64\ucrt64\bin\gcc.exe'
    gxx='D:\msys64\ucrt64\bin\g++.exe'
    cmake_local=(Join-Path (Get-Location) '.tools\native-cmake\cmake\data\bin\cmake.exe')
    framework_csc='C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    ue_dotnet='D:\UE_5.8\Engine\Binaries\ThirdParty\DotNet\10.0\win-x64\dotnet.exe'
    ue='D:\UE_5.8\Engine\Build\Build.version'
    unity='C:\Program Files\Unity Hub'
}
$toolInfo = @{}
foreach ($entry in $candidatePaths.GetEnumerator()) { $toolInfo[$entry.Key] = @{path=$entry.Value;exists=(Test-Path -LiteralPath $entry.Value)} }
$evidence = @{
    captured_at=(Get-Date).ToString('o')
    cpu=$cpuInfo.ProcessorNameString
    logical_processors=[Environment]::ProcessorCount
    os=@{product=$osInfo.ProductName;build=$osInfo.CurrentBuild;ubr=$osInfo.UBR;architecture=[Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()}
    gpu_registry=$gpuInfo
    tools=$toolInfo
    compiler=(& $candidatePaths.gxx --version | Select-Object -First 1)
    ue_build=(Get-Content -LiteralPath $candidatePaths.ue -Raw | ConvertFrom-Json)
    limitations=@('CIM hardware query denied in sandbox; registry inventory used','GPU memory, RAM, storage, thermal and power data not measured','Unity and actual headset not verified','No new packaged game has been tested')
}
$evidence | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $OutputPath -Encoding utf8
Write-Output "environment evidence: $OutputPath"
