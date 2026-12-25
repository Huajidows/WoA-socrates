#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Cleanly uninstalls SM8550-WoA-Camera (4 Windows 11 Virtual Cameras + K60CamHal kernel service).
#>
param(
    [switch]$KeepFiles
)

$ErrorActionPreference = "Continue"
$TargetDir = "C:\K60CamHal"

Write-Host "=== SM8550-WoA-Camera Uninstaller ===" -ForegroundColor Cyan

# 1. Close camera app
Get-Process -Name "WindowsCamera" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

# 2. Unregister virtual cameras + COM server (while FrameServer can cleanly remove entries)
$regExe = Join-Path $TargetDir "k60cam_reg.exe"
if (Test-Path $regExe) {
    Write-Host "[VCAM] Removing 4 Windows 11 Virtual Cameras & COM registration..." -ForegroundColor Yellow
    & $regExe unregister | Out-Host
}

# 3. Stop FrameServer and K60CamHal, then delete kernel service
Write-Host "[SVC] Stopping FrameServer and removing K60CamHal service..." -ForegroundColor Yellow
sc.exe stop FrameServer 2>$null | Out-Null
Start-Sleep -Seconds 2
sc.exe stop K60CamHal 2>$null | Out-Null
Start-Sleep -Seconds 2
sc.exe delete K60CamHal 2>$null | Out-Host

# 4. Optionally remove C:\K60CamHal\
if (-not $KeepFiles -and (Test-Path $TargetDir)) {
    Write-Host "[CLEAN] Removing $TargetDir..." -ForegroundColor Yellow
    Remove-Item $TargetDir -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host "=== Uninstall Complete! ===" -ForegroundColor Cyan
