#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Switch active cellular SIM slot (SIM 1 <-> SIM 2) on Redmi K60 Pro WoA.
#>
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet(1, 2)]
    [int]$Slot,

    [string]$Interface = "蜂窝网络"
)

$slotIdx = $Slot - 1
Write-Host "Switching '$Interface' to SIM $Slot (slotindex=$slotIdx)..." -ForegroundColor Cyan
netsh mbn set slotmapping interface="$Interface" slotindex=$slotIdx | Out-Host
Start-Sleep -Seconds 3
netsh mbn show slotstatus interface="$Interface" | Out-Host
netsh mbn show connection interface="$Interface" | Out-Host
