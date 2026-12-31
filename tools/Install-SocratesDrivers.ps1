#Requires -RunAsAdministrator
<#
.SYNOPSIS
    One-click Windows 11 ARM64 driver installer for Redmi K60 Pro (socrates).
.DESCRIPTION
    1. Copies extracted firmware (socrates_fw_extracted\ or optional firmware\) into System32\drivers\.
    2. Verifies Administrator privileges and enables Test Signing if needed.
    3. Imports public test certificates (certs\*.cer) into Root and TrustedPublisher.
    4. Installs all PnP drivers under .\drivers\ via pnputil (including Adreno740 v2.19.26.8 + ICD JSONs,
       GoodixBerlinTouch v1.1.0.3, ShengKeys v2.4.2.0, QcomAudio v2.5.4.0, QcomPower v2.1.10.0,
       SM8550Perf v2.3.5.0, QcomIris v2.7.0.0 + COM MFT registration).
    5. Installs and registers SocratesModem.sys (AUTO_START) and SocratesNet (MBBCx 5G).
    6. Installs and registers K60CamHal.sys (AUTO_START) + 4 Windows 11 Native Virtual Cameras.
    7. Creates ROOT\QcomSensors via tools\enable-socrates-sensors.ps1 (ALS + auto-rotation).
    8. Installs the GoodixFod v0.4.2.3 Windows Hello fingerprint stack (WBDI driver + WBF engine adapter
       + 1000-nit hardware LHBM FOD overlay service) via tools\Install-GoodixFod.ps1.
    9. Verifies all 20 required firmware and Vulkan ICD files are in place.
#>
param(
    [switch]$SkipModem,
    [switch]$SkipCamera,
    [switch]$SkipCerts,
    [switch]$SkipFirmware,
    [switch]$SkipIris,
    [switch]$SkipSensors,
    [switch]$SkipFingerprint
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not (Test-Path "$Root\drivers") -and (Test-Path "$Root\..\drivers")) {
    $Root = (Resolve-Path "$Root\..").Path
}

Write-Host "=== WoA-socrates v1.3.1 Driver Installer (Redmi K60 Pro / SM8550) ===" -ForegroundColor Cyan
Write-Host "Package root: $Root"

$drvRoot = Join-Path $env:SystemRoot "System32\drivers"

# 0. Deploy user-extracted firmware (socrates_fw_extracted\ or optional firmware\)
if (-not $SkipFirmware) {
    $fwDirs = @("adreno740", "qca", "WinShengFw", "socrates_modem", "socrates_adsp", "socrates_persist", "goodix_persist")
    $sources = @()
    foreach ($cand in @(
        (Join-Path $Root "socrates_fw_extracted"),
        (Join-Path (Split-Path -Parent $Root) "socrates_fw_extracted"),
        (Join-Path $Root "firmware")
    )) {
        if (Test-Path -LiteralPath $cand) { $sources += $cand }
    }
    foreach ($srcRoot in $sources) {
        foreach ($sub in $fwDirs) {
            $s = Join-Path $srcRoot $sub
            if (Test-Path -LiteralPath $s) {
                $d = Join-Path $drvRoot $sub
                New-Item -ItemType Directory -Path $d -Force | Out-Null
                Copy-Item -Path (Join-Path $s "*") -Destination $d -Recurse -Force
                Write-Host "[FW] $srcRoot\$sub -> $d" -ForegroundColor Green
            }
        }
        $gfTa = Join-Path $srcRoot "gfsocrates.elf"
        if (Test-Path -LiteralPath $gfTa) {
            Copy-Item -LiteralPath $gfTa -Destination (Join-Path $drvRoot "gfsocrates.elf") -Force
            Write-Host "[FW] $gfTa -> $drvRoot\gfsocrates.elf" -ForegroundColor Green
        }
    }
}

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
if (-not $SkipIris -and (Test-Path (Join-Path $Root "drivers\QcomIris"))) {
    $pnpOrder += "QcomIris"
}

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

# 3b. Register WinQcomIrisMft COM Media Foundation Transform (64-bit ARM64X + 32-bit x86)
if (-not $SkipIris) {
    $mft64 = Join-Path $env:SystemRoot "System32\WinQcomIrisMft.dll"
    $mft32 = Join-Path $env:SystemRoot "SysWOW64\WinQcomIrisMft_x86.dll"
    if (Test-Path -LiteralPath $mft64) {
        Write-Host "[MFT] Registering WinQcomIrisMft.dll (ARM64X)..." -ForegroundColor Green
        & "$env:SystemRoot\System32\regsvr32.exe" /s $mft64
    }
    if ((Test-Path -LiteralPath $mft32) -and (Test-Path -LiteralPath "$env:SystemRoot\SysWOW64\regsvr32.exe")) {
        Write-Host "[MFT] Registering WinQcomIrisMft_x86.dll (x86)..." -ForegroundColor Green
        & "$env:SystemRoot\SysWOW64\regsvr32.exe" /s $mft32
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

# 6. Sensors: create ROOT\QcomSensors (SSDT keeps ACPI\SHNG0004 disabled with _STA=0)
if (-not $SkipSensors) {
    $snsScript = Join-Path $Root "tools\enable-socrates-sensors.ps1"
    $snsInf = Join-Path $Root "drivers\QcomSensors\QcomSensors.inf"
    if ((Test-Path $snsScript) -and (Test-Path $snsInf)) {
        Write-Host "[SNS] Creating ROOT\QcomSensors and binding QcomSensors.sys ..." -ForegroundColor Green
        try {
            & $snsScript -InfPath $snsInf -SkipPnpUtil
        } catch {
            Write-Warning "QcomSensors root device setup failed (ALS / auto-rotation may stay disabled): $_"
        }
    }
}

# 7. Windows Hello fingerprint: GoodixFod WBDI driver + WBF engine adapter + FOD overlay
if (-not $SkipFingerprint) {
    $fpDir    = Join-Path $Root "drivers\GoodixFod"
    $fpInst   = Join-Path $Root "tools\Install-GoodixFod.ps1"
    $fpInf    = Join-Path $fpDir "GoodixFod.inf"
    if ((Test-Path -LiteralPath $fpInf) -and (Test-Path -LiteralPath $fpInst)) {
        Write-Host "[FP] Installing GoodixFod Windows Hello fingerprint stack ..." -ForegroundColor Green
        try {
            & $fpInst -Root $Root
        } catch {
            Write-Warning "GoodixFod fingerprint installation failed: $($_.Exception.Message)"
            Write-Warning "Fix the issue above (or rerun tools\Install-GoodixFod.ps1) and try again."
        }
    } else {
        Write-Warning "GoodixFod driver/installer not found (drivers\GoodixFod or tools\Install-GoodixFod.ps1); skipping fingerprint."
    }
}

# 8. Preflight verification of all 20 required firmware & Vulkan ICD files
$need = @(
    "$drvRoot\adreno740\gmu_gen70200.bin",
    "$drvRoot\adreno740\a740_sqe.fw",
    "$drvRoot\adreno740\a740_zap.mbn",
    "$drvRoot\qca\hmtbtfw20.tlv",
    "$drvRoot\qca\hmtnv20.bin",
    "$drvRoot\WinShengFw\fw_video\vpu30_4v.mbn",
    "$drvRoot\socrates_modem\modem.mdt",
    "$drvRoot\socrates_modem\modem_dtb.mdt",
    "$drvRoot\socrates_modem\readonly\firmware\image\modem_pr\so\900_0_0.mbn",
    "$drvRoot\socrates_modem\nv_ro\modemst1.img",
    "$drvRoot\socrates_modem\nv_ro\modemst2.img",
    "$drvRoot\socrates_modem\nv_ro\fsg.img",
    "$drvRoot\socrates_modem\nv_ro\fsc.img",
    "$drvRoot\socrates_adsp\adsp.mdt",
    "$drvRoot\socrates_adsp\adsp_dtb.mdt",
    "$drvRoot\socrates_persist\sensors\registry\registry",
    "$drvRoot\gfsocrates.elf",
    "$drvRoot\goodix_persist\cali_data.so",
    "$env:SystemRoot\System32\freedreno_icd.aarch64.json",
    "$env:SystemRoot\SysWOW64\freedreno_icd.x86.json"
)
$missing = @($need | Where-Object { -not (Test-Path -LiteralPath $_) })
if ($missing.Count -gt 0) {
    Write-Warning "Missing required firmware or Vulkan ICD files ($($missing.Count)/$($need.Count)):"
    $missing | ForEach-Object { Write-Warning "  $_" }
    Write-Warning "Run 'python tools\Extract-SocratesFirmware.py' from your own K60 Pro in Android (root + USB debugging),"
    Write-Warning "place socrates_fw_extracted\ next to this installer, and re-run Install-SocratesDrivers.ps1."
} else {
    Write-Host "[OK] All 20 required firmware & Vulkan ICD files verified in place!" -ForegroundColor Green
}

Write-Host ""
Write-Host "=== Installation Complete! ===" -ForegroundColor Cyan
Write-Host "Reboot, then boot Windows:"
Write-Host "  Universal (8G/12G/16G, safe default) -> fastboot boot uefi\UEFI-socrates-v0.7-safe8g-windows.img" -ForegroundColor Yellow
Write-Host "  Experimental 12G (latest stock ROM!) -> fastboot boot uefi\UEFI-socrates-v0.7-12g-experimental-windows.img" -ForegroundColor Yellow
