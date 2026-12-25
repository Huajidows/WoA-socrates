#Requires -RunAsAdministrator
<#
.SYNOPSIS
    One-click Windows 11 ARM64 installer for SM8550-WoA-Camera (Redmi K60 Pro quad-camera stack).
.DESCRIPTION
    1. Checks Test Signing mode (enables it if disabled; reboot required afterwards).
    2. Imports public test certificate (certs\socrates_test.cer) into Root and TrustedPublisher.
    3. Stops WindowsCamera, FrameServer, and any existing K60CamHal service safely.
    4. Deploys K60CamHal.sys, K60CamSource.dll, k60cam_reg.exe, and k60camhal_cli.exe to C:\K60CamHal\.
    5. Registers and starts K60CamHal kernel service (START_TYPE = AUTO_START).
    6. Registers all 4 Windows 11 System Virtual Cameras with persistent _PLD (Rear=90 deg, Front=0 deg).
#>
param(
    [switch]$SkipCerts,
    [int]$RearRotation = 90,
    [int]$FrontRotation = 0
)

$ErrorActionPreference = "Stop"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path

# Locate binaries (Release zip layout: .\bin or .\, repo layout: ..\out)
$BinDir = $null
foreach ($candidate in @(
    (Join-Path $ScriptDir "bin"),
    $ScriptDir,
    (Join-Path $ScriptDir "..\out"),
    (Join-Path $ScriptDir "..\drivers\K60Camera")
)) {
    if (Test-Path (Join-Path $candidate "K60CamHal.sys")) {
        $BinDir = (Resolve-Path $candidate).Path
        break
    }
}
if (-not $BinDir) {
    throw "Could not find K60CamHal.sys / K60CamSource.dll. Please run this script from the extracted Release package."
}

$CertDir = $null
foreach ($candidate in @(
    (Join-Path $ScriptDir "certs"),
    (Join-Path $ScriptDir "..\certs")
)) {
    if (Test-Path (Join-Path $candidate "socrates_test.cer")) {
        $CertDir = (Resolve-Path $candidate).Path
        break
    }
}

$TargetDir = "C:\K60CamHal"
Write-Host "=== SM8550-WoA-Camera Installer (Redmi K60 Pro Quad-Camera) ===" -ForegroundColor Cyan
Write-Host "Source binaries : $BinDir"
Write-Host "Install target  : $TargetDir"

# 1. Check Test Signing
$bcd = bcdedit /enum "{current}" 2>&1 | Out-String
$needRebootForTestSign = $false
if ($bcd -notmatch "testsigning\s+Yes") {
    Write-Warning "Test signing is NOT enabled! Enabling now (a reboot is required before K60CamHal.sys can load)..."
    bcdedit /set testsigning on | Out-Null
    $needRebootForTestSign = $true
}

# 2. Import public test certificate
if (-not $SkipCerts -and $CertDir) {
    $cer = Join-Path $CertDir "socrates_test.cer"
    Write-Host "[CERT] Importing socrates_test.cer -> LocalMachine\Root & TrustedPublisher" -ForegroundColor Yellow
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
}

# 3. Stop active camera consumers and services cleanly
Write-Host "[STOP] Stopping WindowsCamera, FrameServer, and K60CamHal (if running)..." -ForegroundColor Yellow
Get-Process -Name "WindowsCamera" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
sc.exe stop FrameServer 2>$null | Out-Null
Start-Sleep -Seconds 2
sc.exe stop K60CamHal 2>$null | Out-Null
Start-Sleep -Seconds 2

# 4. Copy binaries to C:\K60CamHal\ (required path for k60cam_reg.exe & K60CamSource.dll COM registration)
New-Item -ItemType Directory -Path $TargetDir -Force | Out-Null
foreach ($f in @("K60CamHal.sys", "K60CamSource.dll", "k60cam_reg.exe", "k60camhal_cli.exe")) {
    $src = Join-Path $BinDir $f
    if (-not (Test-Path $src)) {
        throw "Missing required file: $src"
    }
    Copy-Item $src (Join-Path $TargetDir $f) -Force
    Write-Host "  [COPY] $f -> $TargetDir\$f"
}

# 5. Register K60CamHal kernel driver service (AUTO_START)
Write-Host "[SVC] Configuring K60CamHal kernel service (AUTO_START)..." -ForegroundColor Green
$exists = sc.exe query K60CamHal 2>&1 | Out-String
if ($exists -match "1060") {
    sc.exe create K60CamHal binPath= "$TargetDir\K60CamHal.sys" type= kernel start= auto DisplayName= "Redmi K60 Pro Multi-Camera Kernel HAL" | Out-Host
} else {
    sc.exe config K60CamHal binPath= "$TargetDir\K60CamHal.sys" type= kernel start= auto | Out-Host
}

if (-not $needRebootForTestSign) {
    Write-Host "[SVC] Starting K60CamHal..." -ForegroundColor Green
    sc.exe start K60CamHal | Out-Host
    Start-Sleep -Seconds 1
    & "$TargetDir\k60camhal_cli.exe" status | Out-Host
}

# 6. Register 4 Windows 11 Virtual Cameras with persistent _PLD
Write-Host "[VCAM] Registering 4 Windows 11 Virtual Cameras (Rear=$RearRotation deg, Front=$FrontRotation deg)..." -ForegroundColor Green
& "$TargetDir\k60cam_reg.exe" register $RearRotation $FrontRotation | Out-Host

Write-Host ""
if ($needRebootForTestSign) {
    Write-Host "=== Files installed! Reboot now to activate Test Signing and K60CamHal (slots=3). ===" -ForegroundColor Yellow
} else {
    Write-Host "=== Installation Complete! ===" -ForegroundColor Cyan
    Write-Host "Tip: A clean reboot is recommended once so K60CamHal pre-allocates 3x15MB DMA buffers (slots=3) at early boot." -ForegroundColor Yellow
}
