#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Enables WinRM over HTTP (TCP 5985) restricted to the local subnet for remote
    driver installation and verification on Redmi K60 Pro (socrates).
.DESCRIPTION
    1. Switches active network profiles to Private (required by WinRM).
    2. Enables LocalAccountTokenFilterPolicy so local Administrator accounts work over WinRM.
    3. Enables WinRM service (auto-start), Basic auth, and an HTTP listener.
    4. Adds a Windows Firewall rule strictly scoped to RemoteAddress = LocalSubnet (TCP 5985).
    Run tools\Disable-WinRM.ps1 after finishing remote setup to lock down WinRM.
#>
$ErrorActionPreference = "Stop"

Write-Host "=== Enabling Local-Subnet WinRM (TCP 5985) ===" -ForegroundColor Cyan

# 1. Set network profiles to Private
Get-NetConnectionProfile -ErrorAction SilentlyContinue | ForEach-Object {
    if ($_.NetworkCategory -ne "Private") {
        try {
            Set-NetConnectionProfile -InterfaceIndex $_.InterfaceIndex -NetworkCategory Private -ErrorAction Stop
            Write-Host "[NET] Set '$($_.Name)' -> Private" -ForegroundColor Green
        } catch {
            Write-Warning "Could not switch '$($_.Name)' to Private: $_"
        }
    }
}

# 2. Allow local Administrator accounts over remote WinRM
$polPath = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System"
New-ItemProperty -Path $polPath -Name "LocalAccountTokenFilterPolicy" -Value 1 -PropertyType DWord -Force | Out-Null

# 3. Enable WinRM service and HTTP listener (local subnet use)
sc.exe config winrm start= auto | Out-Null
Enable-PSRemoting -Force -SkipNetworkProfileCheck | Out-Null
& winrm set winrm/config/service '@{AllowUnencrypted="true"}' | Out-Null
& winrm set winrm/config/service/auth '@{Basic="true"}' | Out-Null

# 4. Restrict firewall rule strictly to LocalSubnet TCP 5985
Remove-NetFirewallRule -DisplayName "WoA-WinRM-5985-LocalSubnet" -ErrorAction SilentlyContinue | Out-Null
New-NetFirewallRule -DisplayName "WoA-WinRM-5985-LocalSubnet" `
    -Direction Inbound -Protocol TCP -LocalPort 5985 `
    -RemoteAddress LocalSubnet -Action Allow -Profile Private,Domain | Out-Null

Write-Host "[OK] WinRM is ready on LocalSubnet TCP 5985." -ForegroundColor Green
Write-Host "Current IPv4 addresses:" -ForegroundColor Yellow
Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
    Where-Object { $_.IPAddress -notlike "127.*" -and $_.IPAddress -notlike "169.254.*" } |
    Select-Object InterfaceAlias, IPAddress | Format-Table -AutoSize | Out-Host
Write-Host "Reminder: run tools\Disable-WinRM.ps1 once remote setup & verification are complete." -ForegroundColor Yellow
