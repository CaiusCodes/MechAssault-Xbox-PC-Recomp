# mechassault-recomp (developers' check, 2026-12-18): MechAssault has no network sockets open outside multiplayer.
# Starts one copy of the game from a test folder on this PC's real network adapters (no --instance), drives it through
# its own menus with the test pad (XBE_PAD_LIVE) and lists the process's UDP and TCP endpoints (Get-NetUDPEndpoint /
# Get-NetTCPConnection -OwningProcess) and its thread count:
#   1. on the title menu (single player, before any multiplayer)
#   2. in the LAN / Virtual LAN games list (expected: UDP 21000-21002)
#   3. back on the title menu after leaving multiplayer
#   4. in the campaign's profile screen (single player)
# It passes when 1, 3 and 4 have no endpoints at all. Stops only the copy it started. The window stays in the background.
#   powershell -ExecutionPolicy Bypass -File scripts\net_isolation.ps1 -Root <test folder> [-Out <folder>]
param([Parameter(Mandatory = $true)][string]$Root, [string]$Out = "", [string]$Exe = "MechAssault.exe")
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path $Root).Path
if (-not $Out) { $Out = Join-Path $Root "isolation" }
New-Item -ItemType Directory -Force $Out | Out-Null
$live = Join-Path $Root "live-0.txt"
$logFile = Join-Path $Root "logs\mechassault.log"
Set-Content -Path $live -Value "" -NoNewline -Encoding ascii
if (Test-Path $logFile) { Remove-Item $logFile -Force }

$env:XBE_PAD_LIVE = $live
$env:XBE_MENULOG = "1"
$env:XBE_BACKGROUND = "1"
$env:XBE_LOG_LEVEL = "info"
Remove-Item Env:XBE_NETLOG -ErrorAction SilentlyContinue
Remove-Item Env:XBE_PAD_SCRIPT -ErrorAction SilentlyContinue
$proc = Start-Process -FilePath (Join-Path $Root $Exe) -WorkingDirectory $Root -PassThru
$script:pos = 0
$script:lines = New-Object System.Collections.Generic.List[string]
$script:screen = ""

function Read-GameLog {
    if (-not (Test-Path $logFile)) { return }
    $fs = [System.IO.File]::Open($logFile, 'Open', 'Read', 'ReadWrite')
    try {
        $fs.Seek($script:pos, 'Begin') | Out-Null
        $sr = New-Object System.IO.StreamReader($fs)
        $text = $sr.ReadToEnd()
    } finally { $fs.Close() }
    $cut = $text.LastIndexOf("`n")
    if ($cut -lt 0) { return }
    $script:pos += [System.Text.Encoding]::UTF8.GetByteCount($text.Substring(0, $cut + 1))
    foreach ($l in $text.Substring(0, $cut).Split("`n")) {
        $script:lines.Add($l)
        if ($l -match "menulog: screen '(.*)' vt ([0-9A-F]+)") { $script:screen = "$($Matches[1])@$($Matches[2])" }
    }
}
function Wait-Log([string]$pattern, [int]$seconds) {
    $from = $script:lines.Count
    $end = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $end) {
        Read-GameLog
        for ($i = $from; $i -lt $script:lines.Count; $i++) { if ($script:lines[$i] -match $pattern) { return $true } }
        if ($proc.HasExited) { throw "the game ended waiting for '$pattern'" }
        Start-Sleep -Milliseconds 100
    }
    throw "no '$pattern' within $seconds s (screen $script:screen)"
}
function Press([string]$control, [double]$after = 0.6, [int]$hold = 200) {
    Add-Content -Path $live -Value "$control $hold" -Encoding ascii
    Start-Sleep -Milliseconds ([int]($hold + 1000 * $after))
    Read-GameLog
}
Add-Type -Namespace NetIso -Name Native -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern System.IntPtr OpenThread(int access, bool inherit, int id);
[DllImport("kernel32.dll")] public static extern bool CloseHandle(System.IntPtr h);
[DllImport("ntdll.dll")] public static extern int NtQueryInformationThread(System.IntPtr h, int cls, out System.IntPtr info, int len, System.IntPtr ret);
public static long StartOf(int id) {
    System.IntPtr h = OpenThread(0x0040, false, id);  // THREAD_QUERY_INFORMATION
    if (h == System.IntPtr.Zero) return 0;
    System.IntPtr a;
    int st = NtQueryInformationThread(h, 9, out a, System.IntPtr.Size, System.IntPtr.Zero);  // ThreadQuerySetWin32StartAddress
    CloseHandle(h);
    return st == 0 ? a.ToInt64() : 0;
}
'@
# the threads the game has now that it did not have on the title menu before multiplayer, by the module each started in
function Get-NewThreads {
    if ($null -eq $script:firstThreads) { return "" }
    $mods = @($proc.Modules)
    $new = @($proc.Threads | Where-Object { $script:firstThreads -notcontains $_.Id })
    ($new | ForEach-Object {
        $a = [NetIso.Native]::StartOf($_.Id)
        $m = $mods | Where-Object { $a -ge [int64]$_.BaseAddress -and $a -lt ([int64]$_.BaseAddress + $_.ModuleMemorySize) } | Select-Object -First 1
        $off = if ($m) { "{0}+0x{1:X}" -f $m.ModuleName, ($a - [int64]$m.BaseAddress) } else { "0x{0:X}" -f $a }
        "$($_.Id) $off ($($_.ThreadState))"
    }) -join "; "
}
function Get-Sample([string]$where) {
    $udp = @(Get-NetUDPEndpoint -OwningProcess $proc.Id -ErrorAction SilentlyContinue)
    $tcp = @(Get-NetTCPConnection -OwningProcess $proc.Id -ErrorAction SilentlyContinue)
    $proc.Refresh()
    $s = [pscustomobject]@{
        Where   = $where
        Screen  = $script:screen
        UDP     = ($udp | ForEach-Object { "$($_.LocalAddress):$($_.LocalPort)" }) -join ", "
        TCP     = ($tcp | ForEach-Object { "$($_.LocalAddress):$($_.LocalPort)->$($_.RemoteAddress):$($_.RemotePort) $($_.State)" }) -join ", "
        Count   = $udp.Count + $tcp.Count
        Threads = $proc.Threads.Count
        New     = Get-NewThreads
    }
    if ($null -eq $script:firstThreads) { $script:firstThreads = @($proc.Threads | ForEach-Object { $_.Id }) }
    "{0,-34} sockets {1,2}  threads {2,3}  UDP [{3}]  TCP [{4}]  ({5})" -f $s.Where, $s.Count, $s.Threads, $s.UDP, $s.TCP, $s.Screen
    if ($s.New) { "    threads since the title menu: $($s.New)" }
    $script:samples += $s
}
$script:samples = @()
$script:firstThreads = $null
$report = @()
try {
    Wait-Log "menulog: screen 'Main Menu" 120 | Out-Null
    Start-Sleep -Seconds 3
    $report += Get-Sample "1. title menu (before)"
    # Start leaves the title for the campaign's profile screen; B back to the title menu
    for ($i = 0; $i -lt 6 -and $script:screen -like "Main Menu*"; $i++) { Press "start" 1.5 }
    if ($script:screen -like "*Profile Select*") { Press "b" 1.5 }
    Press "down" 0.6
    Press "a" 1.5          # Multiplayer
    Press "down" 0.6
    Press "a" 1.5          # LAN / Virtual LAN (the profile screen, or straight to the games list)
    for ($i = 0; $i -lt 8 -and -not ($script:lines -match "xnet: bind .*:21001"); $i++) { Press "a" 1.0 }
    if (-not ($script:lines -match "xnet: bind .*:21001")) { Wait-Log "xnet: bind .*:21001" 20 | Out-Null }
    Start-Sleep -Seconds 3
    $report += Get-Sample "2. LAN games list (during)"
    for ($i = 0; $i -lt 5 -and -not ($script:screen -like "Main Menu*"); $i++) { Press "b" 1.5 }
    Start-Sleep -Seconds 3
    $report += Get-Sample "3. title menu (after multiplayer)"
    Press "start" 2.0      # the campaign's profile screen
    Start-Sleep -Seconds 2
    $report += Get-Sample "4. campaign profile screen (after)"
} finally {
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force }
}
Read-GameLog
$cleanups = @($script:lines | Where-Object { $_ -match "xnet: (network cleanup|\d+ of the title's sockets)" })
$single = @($script:samples | Where-Object { $_.Where -notlike "2.*" })
$during = @($script:samples | Where-Object { $_.Where -like "2.*" })
$ok = (@($single | Where-Object { $_.Count -gt 0 }).Count -eq 0) -and ($during.Count -eq 1) -and ($during[0].Count -gt 0)
$report += "network cleanup lines in the log: $($cleanups.Count)"
$cleanups | ForEach-Object { $report += "  $_" }
$report += $(if ($ok) { "PASS: no sockets outside multiplayer; the games list had its own" } else { "FAIL" })
$report | Tee-Object -FilePath (Join-Path $Out "net_isolation.txt")
if (-not $ok) { exit 1 }
