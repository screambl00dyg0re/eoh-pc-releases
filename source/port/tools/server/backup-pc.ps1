# tools/server/backup-pc.ps1: the daily copy of the online server's player accounts, on this PC.
#   -Install: copies this script next to the backups and makes the Windows task that starts it once a day
#             (12:00, or as soon as the PC is on again). No admin rights needed.
#   without:  fetches one copy now, checks it, keeps the last 30 days and the first one of each month (a year).
#             After 3 days without a good copy a text file appears on the desktop; it goes away by itself.
param([switch]$Install, [string]$Server = '161.35.189.165', [string]$Folder = 'D:\EoH server backups')
$ErrorActionPreference = 'Stop'
if ($Install) {
    New-Item -ItemType Directory -Force $Folder | Out-Null
    # The accounts are private: only this Windows user, the system and administrators may open the folder.
    icacls $Folder /inheritance:r /grant:r "$($env:USERNAME):(OI)(CI)F" '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' | Out-Null
    Copy-Item $PSCommandPath (Join-Path $Folder 'backup.ps1') -Force
    $run = "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$Folder\backup.ps1`" -Server $Server -Folder `"$Folder`""
    $task = @{
        TaskName = 'EoH server backup'
        Description = 'Daily copy of the Eyes of Heaven online server accounts to this PC.'
        Action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument $run
        Trigger = New-ScheduledTaskTrigger -Daily -At '12:00'
        Settings = New-ScheduledTaskSettingsSet -StartWhenAvailable -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
            -ExecutionTimeLimit (New-TimeSpan -Minutes 5) -RestartCount 3 -RestartInterval (New-TimeSpan -Minutes 30)
    }
    Register-ScheduledTask @task -Force | Out-Null
    'task made: EoH server backup, every day at 12:00'
    return
}
$log = Join-Path $Folder 'log.txt'
$note = Join-Path ([Environment]::GetFolderPath('Desktop')) 'EoH server backup is not working.txt'
$now = Get-Date
$file = Join-Path $Folder ('accounts-{0:yyyy-MM-dd-HHmm}.tar.gz' -f $now)
$part = "$file.part"
try {
    $key = Join-Path $env:USERPROFILE '.ssh\eoh-backup.key'
    $arguments = "-T -i `"$key`" -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=20 -o ServerAliveInterval=10 root@$Server"
    $p = Start-Process "$env:SystemRoot\System32\OpenSSH\ssh.exe" $arguments -NoNewWindow -PassThru `
        -RedirectStandardOutput $part -RedirectStandardError "$part.txt"
    $null = $p.Handle
    if (-not $p.WaitForExit(120000)) { $p.Kill(); throw 'the server did not answer in 2 minutes' }
    $said = ((Get-Content "$part.txt" -Raw) + '').Trim()
    if ($p.ExitCode -ne 0) { throw "ssh ended with $($p.ExitCode): $said" }
    # Unpack it: a cut-off file fails here. The server already checked the accounts themselves.
    $names = & "$env:SystemRoot\System32\tar.exe" -tzf $part
    if ($LASTEXITCODE -ne 0 -or $names -notcontains 'db/shadnet.db') { throw 'the copy is not complete' }
    Move-Item $part $file -Force
    Add-Content $log ('{0:yyyy-MM-dd HH:mm} OK {1} ({2:N0} KB, {3})' -f $now, (Split-Path $file -Leaf), ((Get-Item $file).Length / 1KB), $said)
    Remove-Item $note -ErrorAction SilentlyContinue
    $month = @{}
    foreach ($f in Get-ChildItem $Folder -Filter 'accounts-*.tar.gz' | Sort-Object Name) {
        $first = -not $month.ContainsKey($f.Name.Substring(0, 16)); $month[$f.Name.Substring(0, 16)] = 1
        $age = ($now - $f.LastWriteTime).TotalDays
        if ($age -gt 366 -or ($age -gt 30 -and -not $first)) { Remove-Item $f.FullName }
    }
} catch {
    Add-Content $log ('{0:yyyy-MM-dd HH:mm} FAILED {1}' -f $now, $_)
    $last = Get-ChildItem $Folder -Filter 'accounts-*.tar.gz' | Sort-Object LastWriteTime | Select-Object -Last 1
    if (-not $last -or ($now - $last.LastWriteTime).TotalDays -gt 3) {
        Set-Content $note "The daily copy of the online server's player accounts has not worked for 3 days.`r`nLast error: $_`r`nTell Claude: 'the EoH server backup is not working'. The list is in $log"
    }
    exit 1
} finally {
    Remove-Item $part, "$part.txt" -ErrorAction SilentlyContinue
}
