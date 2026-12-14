[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Archive,
    [Parameter(Mandatory)][string]$Instance,
    [string]$IdentityWorld,
    [guid]$PlayerUuid = [guid]::Empty
)
$ErrorActionPreference = 'Stop'
$sourceId = '00000000-0000-4000-8000-000000000001'
$instanceDir = (Resolve-Path -LiteralPath $Instance).Path
$saves = Join-Path $instanceDir 'saves'
$marker = Join-Path $instanceDir 'mc-ai-gamer/last-world.txt'
$gamerMods = @(Get-ChildItem -LiteralPath (Join-Path $instanceDir 'mods') -File -Filter 'mc-ai-gamer-*.jar' -ErrorAction SilentlyContinue)
if ($gamerMods.Count -ne 1) {
    throw 'Select the game directory of an imported MC AI Gamer instance with one Gamer JAR.'
}
if ($PlayerUuid -eq [guid]::Empty) {
    if (!$IdentityWorld -and (Test-Path -LiteralPath $marker)) {
        $previous = [IO.File]::ReadAllText($marker).Trim()
        if ($previous -match '^AI-Gamer-\d{8}-\d{6}-[a-f0-9]{8}$') { $IdentityWorld = Join-Path $saves $previous }
    }
    if (!$IdentityWorld) { throw 'First create an AI challenge on this device and save and quit, or pass -IdentityWorld with your own local world directory.' }
    $ids = @(Get-ChildItem -LiteralPath (Join-Path $IdentityWorld 'playerdata') -File -Filter '*.dat' |
        Where-Object { $_.BaseName -match '^[a-fA-F0-9]{8}(-[a-fA-F0-9]{4}){3}-[a-fA-F0-9]{12}$' })
    if ($ids.Count -ne 1) { throw 'Cannot identify a single player. Pass your own single-player world or -PlayerUuid.' }
    $PlayerUuid = [guid]$ids[0].BaseName
}

# These five handoff worlds have exactly one synthetic player. Preserve the byte order of the NBT int array.
function Set-HostUuid([string]$Path) {
    $inputFile = [IO.File]::OpenRead($Path)
    $raw = New-Object IO.MemoryStream
    try {
        $gzip = [IO.Compression.GZipStream]::new($inputFile,[IO.Compression.CompressionMode]::Decompress)
        try { $gzip.CopyTo($raw) } finally { $gzip.Dispose() }
        [byte[]]$bytes = $raw.ToArray()
    } finally { $inputFile.Dispose(); $raw.Dispose() }
    [byte[]]$head = 11,0,4,85,85,73,68,0,0,0,4
    $sourceHex=([guid]$sourceId).ToString('N')
    $targetHex=$PlayerUuid.ToString('N')
    [byte[]]$old = for ($i=0;$i -lt 32;$i+=2) { [Convert]::ToByte($sourceHex.Substring($i,2),16) }
    [byte[]]$new = for ($i=0;$i -lt 32;$i+=2) { [Convert]::ToByte($targetHex.Substring($i,2),16) }
    [byte[]]$pattern = $head + $old
    $offset = -1
    for ($i=0; $i -le $bytes.Length-$pattern.Length; $i++) {
        if ($bytes[$i] -ne $pattern[0]) { continue }
        $j=1
        while ($j -lt $pattern.Length -and $bytes[$i+$j] -eq $pattern[$j]) { $j++ }
        if ($j -eq $pattern.Length) {
            if ($offset -ne -1) { throw "Ambiguous player UUID in $Path" }
            $offset = $i+$head.Length
        }
    }
    if ($offset -eq -1) { throw "Expected handoff player UUID missing in $Path" }
    [Array]::Copy($new,0,$bytes,$offset,16)
    $outputFile = [IO.File]::Create($Path)
    try {
        $gzip = [IO.Compression.GZipStream]::new($outputFile,[IO.Compression.CompressionMode]::Compress)
        try { $gzip.Write($bytes,0,$bytes.Length) } finally { $gzip.Dispose() }
    } finally { $outputFile.Dispose() }
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[void][IO.Directory]::CreateDirectory($saves)
$zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Archive).Path)
$stage = Join-Path $saves ('.mc-import-'+[guid]::NewGuid().ToString('N'))
try {
    $manifestEntry=$zip.GetEntry('checkpoint.json')
    if (!$manifestEntry) { throw 'Missing checkpoint.json' }
    $reader=[IO.StreamReader]::new($manifestEntry.Open())
    try { $meta=$reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
    if ($meta.world -notmatch '^(AI-Gamer-\d{8}-\d{6}-[a-f0-9]{8}|archery-[a-f0-9-]{36})$') { throw 'Invalid world name' }
    $destination=Join-Path $saves $meta.world
    if (Test-Path -LiteralPath $destination) { throw 'The destination world already exists. Use a separate instance for another branch.' }
    [void][IO.Directory]::CreateDirectory($stage)
    foreach ($item in $meta.files.PSObject.Properties) {
        $relative=$item.Name
        if ($relative -notmatch '^[a-zA-Z0-9_./+-]+$' -or $relative -match '(^/|(^|/)\.{1,2}(/|$)|//)') { throw 'Invalid save path' }
        $entry=$zip.GetEntry('saves/'+$meta.world+'/'+$relative)
        if (!$entry) { throw "Missing $relative" }
        $out=[IO.Path]::GetFullPath((Join-Path $stage $relative))
        if (!$out.StartsWith($stage+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid save path' }
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($out))
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$out)
        if ((Get-FileHash -LiteralPath $out -Algorithm SHA256).Hash -ne $item.Value) { throw "Checksum mismatch: $relative" }
    }
    if ($PlayerUuid.ToString() -ne $sourceId) {
        Set-HostUuid (Join-Path $stage 'level.dat')
        Set-HostUuid (Join-Path $stage "playerdata/$sourceId.dat")
        foreach ($path in "playerdata/$sourceId.dat","advancements/$sourceId.json","stats/$sourceId.json","data/mc_ai_gamer_recovery_$sourceId.dat") {
            $file=Join-Path $stage $path
            if (Test-Path -LiteralPath $file) { Rename-Item -LiteralPath $file -NewName ([IO.Path]::GetFileName($file).Replace($sourceId,$PlayerUuid.ToString())) }
        }
    }
    [IO.Directory]::Move($stage,$destination)
    if ($meta.world -like 'AI-Gamer-*') {
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($marker))
        [IO.File]::WriteAllText($marker,$meta.world)
    }
    Write-Output "Restored $destination"
} finally {
    $zip.Dispose()
    if (Test-Path -LiteralPath $stage) {
        $resolved=(Resolve-Path -LiteralPath $stage).Path
        if ([IO.Path]::GetDirectoryName($resolved) -eq $saves -and [IO.Path]::GetFileName($resolved) -match '^\.mc-import-[0-9a-f]{32}$') {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
