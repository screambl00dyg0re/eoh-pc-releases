# tools/online-test/unplug.ps1 AP_DIR: the "internet dies" test of run.sh --trouble WHO:unplug:S.
# run.sh starts it once with admin rights (one Windows "Yes" at the start of the run). It waits, then cuts copy WHO's
# whole connection with clumsy (C:\eoh-pc\tools\clumsy, WinDivert): its game traffic (UDP port 3658 for A, 3659 for B)
# AND its link to the shadNet server (its TCP connections to port 31313, encrypted 31317), both ways. SPARTAN_NET_TEST_TROUBLE drop
# only cuts the game traffic; this one is what a player whose internet goes away looks like.
#   AP_DIR\unplug-ready      written at start (admin rights given)
#   AP_DIR\unplug-now        run.sh: cut now (the trouble line came at fight second S); the file holds A or B
#   AP_DIR\unplug-started    written with the filter used
#   AP_DIR\unplug-end        run.sh: the internet comes back (both fights are over, or the run ends)
#   AP_DIR\unplug-stopped    written when clumsy is closed
# It gives up by itself after 20 minutes, and always closes clumsy before it ends.
param([Parameter(Mandatory)][string]$Ap)
$ErrorActionPreference = 'Stop'
$clumsy = 'C:\eoh-pc\tools\clumsy\clumsy.exe'
$deadline = (Get-Date).AddMinutes(20)
$proc = $null
function Note([string]$name, [string]$text) { Set-Content -LiteralPath (Join-Path $Ap $name) -Value $text -Encoding ascii }
try {
    Note 'unplug-ready' "admin=$(([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator))"
    while (-not (Test-Path (Join-Path $Ap 'unplug-now'))) {
        if ((Get-Date) -gt $deadline -or (Test-Path (Join-Path $Ap 'unplug-end'))) { Note 'unplug-stopped' 'never cut'; exit 0 }
        Start-Sleep -Milliseconds 200
    }
    $who = (Get-Content -LiteralPath (Join-Path $Ap 'unplug-now') -Raw).Trim()
    $udp = if ($who -eq 'A') { 3658 } else { 3659 }
    $owner = (Get-NetUDPEndpoint -LocalPort $udp -ErrorAction SilentlyContinue | Select-Object -First 1).OwningProcess
    $ports = @()
    if ($owner) { $ports = @(Get-NetTCPConnection -OwningProcess $owner -RemotePort 31313, 31317 -ErrorAction SilentlyContinue | ForEach-Object { $_.LocalPort }) }
    $parts = @("udp.SrcPort == $udp", "udp.DstPort == $udp")
    foreach ($p in $ports) { $parts += "tcp.SrcPort == $p"; $parts += "tcp.DstPort == $p" }
    # loopback (both copies on this PC): every packet passes as 'outbound' and is only caught with it (clumsy main.c)
    $filter = 'outbound and (' + ($parts -join ' or ') + ')'
    $cargs = @('--filter', "`"$filter`"", '--drop', 'on', '--drop-inbound', 'on', '--drop-outbound', 'on', '--drop-chance', '100.0')
    $proc = Start-Process -FilePath $clumsy -ArgumentList $cargs -WorkingDirectory (Split-Path $clumsy) -WindowStyle Minimized -PassThru
    Note 'unplug-started' "copy $who (process $owner): $filter; server links $($ports.Count); clumsy process $($proc.Id) at $(Get-Date -Format HH:mm:ss.fff)"
    while (-not (Test-Path (Join-Path $Ap 'unplug-end')) -and (Get-Date) -lt $deadline -and -not $proc.HasExited) { Start-Sleep -Milliseconds 200 }
} finally {
    if ($proc -and -not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    Get-Process clumsy -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $clumsy } | Stop-Process -Force -ErrorAction SilentlyContinue
    if (Test-Path (Join-Path $Ap 'unplug-now')) { Note 'unplug-stopped' "clumsy closed at $(Get-Date -Format HH:mm:ss.fff)" }
}
