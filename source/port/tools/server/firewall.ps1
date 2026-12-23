# firewall.ps1 -Mode add|remove -Server PATH -Log PATH: inbound rules for the shadNet server (run elevated;
# host-at-home.sh starts it). Old rules of the same name always go first.
param([string]$Mode = 'add', [string]$Server, [string]$Log)
Get-NetFirewallRule -DisplayName 'EoH online server*' -ErrorAction SilentlyContinue | Remove-NetFirewallRule
if ($Mode -eq 'add') {
  New-NetFirewallRule -DisplayName 'EoH online server: TCP' -Direction Inbound -Action Allow -Program $Server -Protocol TCP -LocalPort 31313,31315 -Profile Any | Out-Null
  New-NetFirewallRule -DisplayName 'EoH online server: UDP' -Direction Inbound -Action Allow -Program $Server -Protocol UDP -LocalPort 31314 -Profile Any | Out-Null
}
"firewall: $Mode done, " + @(Get-NetFirewallRule -DisplayName 'EoH online server*' -ErrorAction SilentlyContinue).Count + " rules" | Out-File $Log -Encoding ascii
