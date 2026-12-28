#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Disables WinRM completely and disables TCP 5985 inbound firewall rules after
    finishing remote WoA setup and verification.
.NOTES
    If executed over an active WinRM session, the remote connection will drop
    immediately as expected. You can re-enable WinRM anytime later via
    tools\Enable-WinRM.ps1 or `Enable-PSRemoting -Force`.
#>
$ErrorActionPreference = "Continue"

Write-Host "=== Disabling WinRM & Locking Down TCP 5985 ===" -ForegroundColor Cyan

Remove-NetFirewallRule -DisplayName "WoA-WinRM-5985-LocalSubnet" -ErrorAction SilentlyContinue | Out-Null
Disable-NetFirewallRule -DisplayGroup "Windows Remote Management" -ErrorAction SilentlyContinue | Out-Null
Disable-PSRemoting -Force -ErrorAction SilentlyContinue | Out-Null
Stop-Service WinRM -Force -ErrorAction SilentlyContinue
Set-Service WinRM -StartupType Disabled -ErrorAction SilentlyContinue
Remove-ItemProperty -Path "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System" `
    -Name "LocalAccountTokenFilterPolicy" -ErrorAction SilentlyContinue

Write-Host "[OK] WinRM disabled and TCP 5985 inbound firewall rules disabled." -ForegroundColor Green
