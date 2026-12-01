# breakdown-recomp: writes the release zip so that Linux tools unpack it as well as Windows does (players on the Steam
# Deck or Linux unpack it with unzip, Ark or bsdtar and run it under Proton).
#   - entry names use "/" (Compress-Archive in Windows PowerShell 5.1 writes "\", which unzip warns about and
#     turns into folders without the execute bit, so nothing inside can be opened)
#   - Unix permissions: folders and .exe/.bat 0755, other files 0644 (tar.exe would store 0777 for everything)
# usage: powershell -ExecutionPolicy Bypass -File tools\make_zip.ps1 <folder to zip> <out.zip>
param([Parameter(Mandatory)][string]$Folder, [Parameter(Mandatory)][string]$Zip)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = (Resolve-Path $Folder).Path.TrimEnd('\')
$base = Split-Path $root -Parent
if (Test-Path $Zip) { Remove-Item $Zip }
$fs = [System.IO.File]::Open($Zip, [System.IO.FileMode]::CreateNew)
$archive = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create)
# made-by Unix (3) is what tells unzip to use the high 16 bits as the mode; .NET sets it when ExternalAttributes has them
function Set-Mode($entry, [int]$mode) { $entry.ExternalAttributes = ($mode -shl 16) }
try {
    $items = @(Get-Item $root) + @(Get-ChildItem $root -Recurse -Force | Sort-Object FullName)
    foreach ($item in $items) {
        $name = $item.FullName.Substring($base.Length + 1).Replace('\', '/')
        if ($item.PSIsContainer) {
            $e = $archive.CreateEntry($name + '/')
            Set-Mode $e 0x41ED  # drwxr-xr-x
            continue
        }
        $e = $archive.CreateEntry($name, [System.IO.Compression.CompressionLevel]::Optimal)
        $e.LastWriteTime = $item.LastWriteTime
        $exec = $item.Extension -in '.exe', '.bat', '.sh'
        Set-Mode $e $(if ($exec) { 0x81ED } else { 0x81A4 })  # -rwxr-xr-x / -rw-r--r--
        $in = [System.IO.File]::OpenRead($item.FullName)
        $out = $e.Open()
        try { $in.CopyTo($out) } finally { $out.Dispose(); $in.Dispose() }
    }
} finally {
    $archive.Dispose()
    $fs.Dispose()
}

# .NET Framework writes "made by" FAT (0), and unzip then ignores the Unix mode: set it to Unix (3) in every central
# directory record (signature 50 4B 01 02, "version made by" high byte at +5)
$bytes = [System.IO.File]::ReadAllBytes((Resolve-Path $Zip).Path)
$eocd = -1
for ($i = $bytes.Length - 22; $i -ge 0; $i--) {
    if ($bytes[$i] -eq 0x50 -and $bytes[$i + 1] -eq 0x4B -and $bytes[$i + 2] -eq 5 -and $bytes[$i + 3] -eq 6) { $eocd = $i; break }
}
if ($eocd -lt 0) { throw "no end of central directory in $Zip" }
$count = [BitConverter]::ToUInt16($bytes, $eocd + 10)
$at = [BitConverter]::ToUInt32($bytes, $eocd + 16)
for ($n = 0; $n -lt $count; $n++) {
    if ([BitConverter]::ToUInt32($bytes, $at) -ne 0x02014B50) { throw "bad central directory record $n in $Zip" }
    $bytes[$at + 5] = 3
    $at += 46 + [BitConverter]::ToUInt16($bytes, $at + 28) + [BitConverter]::ToUInt16($bytes, $at + 30) +
           [BitConverter]::ToUInt16($bytes, $at + 32)
}
[System.IO.File]::WriteAllBytes((Resolve-Path $Zip).Path, $bytes)
Write-Output "$Zip written from $root ($count entries)"
