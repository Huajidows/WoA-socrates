#Requires -RunAsAdministrator
<#
.SYNOPSIS
    One-click Windows 11 ARM64 driver installer for Redmi K60 Pro (socrates).
.DESCRIPTION
    1. Verifies Administrator privileges and checks Test Signing status.
    2. Imports public test certificates (certs\*.cer) into Root and TrustedPublisher.
    3. Installs all PnP drivers under .\drivers\ via pnputil.
    4. Installs and registers SocratesModem.sys (AUTO_START) and SocratesNet (MBBCx 5G).
    5. Installs and registers K60CamHal.sys (AUTO_START) + 4 Windows 11 Native Virtual Cameras.
#>
param(
    [switch]$SkipModem,
    [switch]$SkipCamera,
    [switch]$SkipCerts
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not (Test-Path "$Root\drivers") -and (Test-Path "$Root\..\drivers")) {
    $Root = (Resolve-Path "$Root\..").Path
}

Write-Host "=== WoA-socrates Driver Installer (Redmi K60 Pro / SM8550) ===" -ForegroundColor Cyan
Write-Host "Package root: $Root"

# 1. Check Test Signing
$bcd = bcdedit /enum "{current}" 2>&1 | Out-String
if ($bcd -notmatch "testsigning\s+Yes") {
    Write-Warning "Test signing is NOT enabled! Enabling now (reboot required afterwards)..."
    bcdedit /set testsigning on | Out-Null
}

# 2. Import public test certificates
if (-not $SkipCerts -and (Test-Path "$Root\certs")) {
    Get-ChildItem "$Root\certs\*.cer" | ForEach-Object {
        Write-Host "[CERT] Importing $($_.Name) -> Root & TrustedPublisher" -ForegroundColor Yellow
        Import-Certificate -FilePath $_.FullName -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
        Import-Certificate -FilePath $_.FullName -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
    }
}

# 3. Install PnP drivers
$pnpOrder = @(
    "Adreno740",
    "GoodixBerlinTouch",
    "SocratesAdsp",
    "QcomAudio",
    "QcomPower",
    "QcomSensors",
    "SM8550Perf",
    "QcomUsb",
    "QcomBt7850",
    "ShengKeys"
)

foreach ($name in $pnpOrder) {
    $dir = Join-Path $Root "drivers\$name"
    if (Test-Path $dir) {
        $infs = Get-ChildItem $dir -Filter "*.inf"
        foreach ($inf in $infs) {
            Write-Host "[PNP] Installing $name ($($inf.Name))..." -ForegroundColor Green
            pnputil /add-driver $inf.FullName /install | Out-Host
        }
    }
}

# 4. Install 5G Baseband (SocratesModem.sys + SocratesNet MBBCx)
if (-not $SkipModem) {
    $modemDir = Join-Path $Root "drivers\SocratesModem"
    $modemSys = Join-Path $modemDir "SocratesModem.sys"
    $netInf   = Join-Path $modemDir "SocratesNet.inf"
    $ctlExe   = Join-Path $modemDir "socrates_modem_ctl.exe"

    if (Test-Path $modemSys) {
        Write-Host "[5G] Installing SocratesModem.sys (AUTO_START)..." -ForegroundColor Green
        sc.exe stop SocratesModem 2>$null | Out-Null
        Start-Sleep -Seconds 1
        Copy-Item $modemSys "$env:SystemRoot\System32\drivers\SocratesModem.sys" -Force
        if (Test-Path $ctlExe) {
            Copy-Item $ctlExe "$env:SystemRoot\System32\socrates_modem_ctl.exe" -Force
        }
        $exists = sc.exe query SocratesModem 2>&1 | Out-String
        if ($exists -match "1060") {
            sc.exe create SocratesModem binPath= "System32\drivers\SocratesModem.sys" type= kernel start= auto DisplayName= "Redmi K60 Pro 5G Baseband Driver" | Out-Null
        } else {
            sc.exe config SocratesModem binPath= "System32\drivers\SocratesModem.sys" start= auto | Out-Null
        }
    }

    if ((Test-Path $netInf) -and (Test-Path $ctlExe)) {
        Write-Host "[5G] Installing SocratesNet (MBBCx 1.0 + MBIMEx 2.0)..." -ForegroundColor Green
        & $ctlExe install-net $netInf | Out-Host
        pnputil /add-driver $netInf /install | Out-Host
    }

    if (-not (Test-Path "$env:SystemRoot\System32\drivers\socrates_modem\modem.mdt")) {
        Write-Warning "Firmware not found at C:\Windows\System32\drivers\socrates_modem\modem.mdt"
        Write-Warning "Please run tools\Extract-SocratesFirmware.py from your own K60 Pro in Android and copy socrates_modem\ & socrates_adsp\ into C:\Windows\System32\drivers\."
    }
}

# 5. Install Native Quad-Camera Stack (K60CamHal.sys + K60CamSource.dll + 4 Virtual Cameras)
if (-not $SkipCamera) {
    $camDir = Join-Path $Root "drivers\K60Camera"
    $camHal = Join-Path $camDir "K60CamHal.sys"
    if (Test-Path $camHal) {
        $camTarget = "C:\K60CamHal"
        Write-Host "[CAM] Installing Redmi K60 Pro Native Quad-Camera (K60CamHal + FrameServer Virtual Cameras)..." -ForegroundColor Green
        Get-Process -Name "WindowsCamera" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        sc.exe stop FrameServer 2>$null | Out-Null
        Start-Sleep -Seconds 2
        sc.exe stop K60CamHal 2>$null | Out-Null
        Start-Sleep -Seconds 2

        New-Item -ItemType Directory -Path $camTarget -Force | Out-Null
        foreach ($f in @("K60CamHal.sys", "K60CamSource.dll", "k60cam_reg.exe", "k60camhal_cli.exe")) {
            $src = Join-Path $camDir $f
            if (Test-Path $src) { Copy-Item $src (Join-Path $camTarget $f) -Force }
        }

        $exists = sc.exe query K60CamHal 2>&1 | Out-String
        if ($exists -match "1060") {
            sc.exe create K60CamHal binPath= "$camTarget\K60CamHal.sys" type= kernel start= auto DisplayName= "Redmi K60 Pro Multi-Camera Kernel HAL" | Out-Null
        } else {
            sc.exe config K60CamHal binPath= "$camTarget\K60CamHal.sys" type= kernel start= auto | Out-Null
        }
        sc.exe start K60CamHal 2>$null | Out-Null
        if (Test-Path "$camTarget\k60cam_reg.exe") {
            & "$camTarget\k60cam_reg.exe" register 90 0 | Out-Host
        }
    }
}

Write-Host ""
Write-Host "=== Installation Complete! Please reboot and boot via UEFI-socrates-v0.7-safe8g-windows.img ===" -ForegroundColor Cyan
