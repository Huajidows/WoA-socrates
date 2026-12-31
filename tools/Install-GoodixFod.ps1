#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Install/update the GoodixFod Windows Hello fingerprint stack for Redmi K60 Pro (socrates).

.DESCRIPTION
    Installs the three components of the Goodix FOD stack:
      * GoodixFod.sys / GoodixFod.inf  - WBDI fingerprint driver (ROOT\GOODIX_FOD)
      * GoodixFodEngine.dll            - WBF engine adapter in System32\WinBioPlugins
      * GoodixFodOverlay.exe           - LocalSystem FOD illumination service (GoodixFodOverlay)

    The release-built files must be in drivers\GoodixFod:
        GoodixFod.inf, GoodixFod.sys, GoodixFod.cat (signed with certs\socrates_test.cer),
        GoodixFodEngine.dll, GoodixFodOverlay.exe

    The signing certificate must already be trusted (tools\Install-SocratesDrivers.ps1
    imports certs\*.cer before calling this script; a test-signed standalone build needs
    its own cert imported first).

    Goodix TA / calibration files are proprietary and are not part of the repository.
    If present, they are copied from:
        drivers\GoodixFod\firmware\gfsocrates.elf + goodix_persist\
        firmware\gfsocrates.elf + goodix_persist\               (package root)
        socrates_fw_extracted\gfsocrates.elf + goodix_persist\  (Extract-SocratesFirmware.py output)
        ..\socrates_fw_extracted\gfsocrates.elf + goodix_persist\
    Otherwise the copies already in System32\drivers are kept.  goodix_state (enrolled
    templates) is never wiped by this script.

.PARAMETER Root
    Package root containing drivers\ and tools\. Defaults to the parent of this script.
#>
param(
    [string]$Root = ''
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

if (-not $Root) {
    $Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
}
if (-not (Test-Path -LiteralPath (Join-Path $Root 'drivers\GoodixFod'))) {
    throw "drivers\GoodixFod was not found under '$Root'."
}
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') {
    throw "GoodixFod is ARM64 only (PROCESSOR_ARCHITECTURE=$env:PROCESSOR_ARCHITECTURE)."
}

$fpDir            = Join-Path $Root 'drivers\GoodixFod'
$sysDir           = Join-Path $env:SystemRoot 'System32\drivers'
$winbioPlugins    = Join-Path $env:SystemRoot 'System32\WinBioPlugins'
$overlayDir       = Join-Path $env:ProgramFiles 'GoodixFod'
$overlayDst       = Join-Path $overlayDir 'GoodixFodOverlay.exe'
$svc              = 'GoodixFod'
$overlaySvc       = 'GoodixFodOverlay'
$hwid             = 'ROOT\GOODIX_FOD'
$dbGuid           = '{53C0A7F4-2F8C-4C1A-9B6D-534F43524154}'
$inf              = Join-Path $fpDir 'GoodixFod.inf'
$cat              = Join-Path $fpDir 'GoodixFod.cat'
$pkgSys           = Join-Path $fpDir 'GoodixFod.sys'
$pkgEng           = Join-Path $fpDir 'GoodixFodEngine.dll'
$pkgOvl           = Join-Path $fpDir 'GoodixFodOverlay.exe'
$engDst           = Join-Path $winbioPlugins 'GoodixFodEngine.dll'
$taDst            = Join-Path $sysDir 'gfsocrates.elf'
$persistDst       = Join-Path $sysDir 'goodix_persist'
$stateDir         = Join-Path $sysDir 'goodix_state'
$log              = 'C:\Users\Public\socrates_fp.log'
$fodLog           = 'C:\Users\Public\socrates_fod.log'

function Section([string]$Msg) {
    Write-Host ''
    Write-Host "=== $Msg ===" -ForegroundColor Cyan
}

# Windows PowerShell 5.1 ignores $PSNativeCommandUseErrorActionPreference and converts
# any stderr line from native tools (net.exe / sc.exe / pnputil.exe) into a terminating
# NativeCommandError when $ErrorActionPreference = 'Stop'. Run native calls under 'Continue'
# and return stdout+stderr + exit code explicitly.
function Invoke-NativeCapture {
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [string[]]$Arguments = @()
    )
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $out = (& $FilePath @Arguments 2>&1 | Out-String)
        $code = $LASTEXITCODE
        return [pscustomobject]@{ ExitCode = $code; Output = $out }
    } finally {
        $ErrorActionPreference = $prev
    }
}

foreach ($f in @($inf, $pkgSys, $pkgEng, $pkgOvl, $cat)) {
    if (-not (Test-Path -LiteralPath $f)) {
        throw "Missing release file: $f  (build and sign the GoodixFod package before installing; the catalog must be signed)."
    }
}

# Distinguish "service absent" (1060), "exists" (1) and "marked for deletion"
# (1072 / 0x430).  sc.exe messages are localized, so query the SCM directly.
$svcProbeSrc = @'
using System;
using System.Runtime.InteropServices;
public static class GoodixFodSvcProbe {
  [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  private static extern IntPtr OpenSCManagerW(string machine, string database, uint access);
  [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  private static extern IntPtr OpenServiceW(IntPtr scm, string name, uint access);
  [DllImport("advapi32.dll", SetLastError=true)]
  private static extern bool CloseServiceHandle(IntPtr h);
  public static int State(string name) {
    IntPtr scm = OpenSCManagerW(null, null, 0x0001);
    if (scm == IntPtr.Zero) return 99;
    IntPtr svc = OpenServiceW(scm, name, 0x0004);
    int err = Marshal.GetLastWin32Error();
    if (svc != IntPtr.Zero) { CloseServiceHandle(svc); CloseServiceHandle(scm); return 1; }
    CloseServiceHandle(scm);
    if (err == 1060) return 0;
    if (err == 1072) return 2;
    return err;
  }
}
'@
function Get-GoodixFodSvcState {
    try {
        if (-not ('GoodixFodSvcProbe' -as [type])) {
            Add-Type -TypeDefinition $svcProbeSrc -ErrorAction Stop
        }
        return [GoodixFodSvcProbe]::State($svc)
    } catch { return 99 }
}

# ---------------------------------------------------------------------------
# 1) stop the users of the WBDI device / overlay
# ---------------------------------------------------------------------------
Section 'Stopping Windows Biometric Service'
$null = Invoke-NativeCapture -FilePath 'net.exe' -Arguments @('stop', 'WbioSrvc')
for ($w = 0; $w -lt 40; $w++) {
    $ws = Get-Service -Name WbioSrvc -ErrorAction SilentlyContinue
    if (-not $ws -or $ws.Status -eq 'Stopped') { break }
    Start-Sleep -Milliseconds 250
}
try {
    Get-CimInstance Win32_Service -Filter "Name='WbioSrvc'" -ErrorAction Stop |
        Where-Object { $_.ProcessId -gt 0 } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
} catch { }
Start-Sleep -Milliseconds 500

Section 'Stopping GoodixFodOverlay service'
$null = Invoke-NativeCapture -FilePath 'sc.exe' -Arguments @('stop', $overlaySvc)
for ($w = 0; $w -lt 20; $w++) {
    $os = Get-Service -Name $overlaySvc -ErrorAction SilentlyContinue
    if (-not $os -or $os.Status -eq 'Stopped') { break }
    Start-Sleep -Milliseconds 250
}
Get-Process -Name $overlaySvc -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

# ---------------------------------------------------------------------------
# 2) pending-delete check for the WBDI driver service (0x430 protection)
# ---------------------------------------------------------------------------
Section 'Checking GoodixFod driver service state'
$svcState = Get-GoodixFodSvcState
if ($svcState -eq 2) {
    for ($w = 0; $w -lt 20 -and $svcState -eq 2; $w++) {
        Start-Sleep -Milliseconds 500
        $svcState = Get-GoodixFodSvcState
    }
}
if ($svcState -eq 2) {
    Write-Host '[fp] The GoodixFod driver service is marked for deletion (0x430).' -ForegroundColor Red
    Write-Host '     Windows only clears this at reboot. Reboot and run the installer again.' -ForegroundColor Yellow
    $null = Invoke-NativeCapture -FilePath 'net.exe' -Arguments @('start', 'WbioSrvc')
    $null = Invoke-NativeCapture -FilePath 'sc.exe' -Arguments @('start', $overlaySvc)
    throw 'The GoodixFod driver service is marked for deletion; reboot Windows and rerun the installer.'
}
if ($svcState -eq 1) {
    Write-Host '[fp] existing GoodixFod driver service found; updating in place (not deleting it).' -ForegroundColor DarkGray
} elseif ($svcState -eq 0) {
    Write-Host '[fp] no existing GoodixFod driver service.' -ForegroundColor DarkGray
} else {
    Write-Host ("[fp] service state query returned {0}; continuing." -f $svcState) -ForegroundColor DarkGray
}

# ---------------------------------------------------------------------------
# 3) Goodix TA / calibration / state (proprietary files are NOT in git)
# ---------------------------------------------------------------------------
Section 'Preparing Goodix TA, calibration and state'
$taSrc = $null
$persistSrc = $null
foreach ($d in @(
    (Join-Path $fpDir 'firmware'),
    (Join-Path $Root 'firmware'),
    (Join-Path $Root 'socrates_fw_extracted'),
    (Join-Path (Split-Path -Parent $Root) 'socrates_fw_extracted')
)) {
    if (-not $taSrc -and (Test-Path -LiteralPath (Join-Path $d 'gfsocrates.elf'))) {
        $taSrc = Join-Path $d 'gfsocrates.elf'
    }
    if (-not $persistSrc -and (Test-Path -LiteralPath (Join-Path $d 'goodix_persist'))) {
        $persistSrc = Join-Path $d 'goodix_persist'
    }
}
if ($taSrc) {
    Copy-Item -LiteralPath $taSrc -Destination $taDst -Force
    Write-Host "[files] $taDst ($((Get-Item -LiteralPath $taDst).Length) B)"
} elseif (Test-Path -LiteralPath $taDst) {
    Write-Host "[files] keeping existing $taDst ($((Get-Item -LiteralPath $taDst).Length) B)" -ForegroundColor DarkGray
}
if ($persistSrc) {
    New-Item -ItemType Directory -Force -Path $persistDst | Out-Null
    Copy-Item -Path (Join-Path $persistSrc '*') -Destination $persistDst -Force
    Write-Host "[files] $persistDst ($((Get-ChildItem -LiteralPath $persistDst -File -ErrorAction SilentlyContinue).Count) files)"
} elseif (Test-Path -LiteralPath $persistDst) {
    Write-Host "[files] keeping existing $persistDst" -ForegroundColor DarkGray
}
New-Item -ItemType Directory -Force -Path $stateDir | Out-Null
$stateCount = @(Get-ChildItem -LiteralPath $stateDir -File -ErrorAction SilentlyContinue).Count
if ($stateCount -gt 0) {
    Write-Host "[state] keeping $stateCount file(s) in goodix_state (enrolled templates are preserved)." -ForegroundColor Cyan
} else {
    Write-Host '[state] goodix_state is empty: Windows Hello enrollment will create the first template.' -ForegroundColor DarkGray
}
if (-not (Test-Path -LiteralPath $taDst)) {
    Write-Warning "Goodix TA firmware not found: $taDst. Put gfsocrates.elf in drivers\GoodixFod\firmware\ (not tracked by git) before using Windows Hello."
}
if (-not (Test-Path -LiteralPath (Join-Path $persistDst 'cali_data.so'))) {
    Write-Warning "Goodix calibration not found under $persistDst. Put goodix_persist\ in drivers\GoodixFod\firmware\ (not tracked by git)."
}

# ---------------------------------------------------------------------------
# 4) WBF engine adapter -> System32\WinBioPlugins
# ---------------------------------------------------------------------------
Section 'Installing WBF engine adapter to WinBioPlugins'
New-Item -ItemType Directory -Force -Path $winbioPlugins | Out-Null
$engineOld = "$engDst.old"
if (-not (Test-Path -LiteralPath $engDst) -and (Test-Path -LiteralPath $engineOld)) {
    try { Move-Item -LiteralPath $engineOld -Destination $engDst -Force -ErrorAction Stop } catch { }
}
$engineSame = $false
if (Test-Path -LiteralPath $engDst) {
    try {
        $hDst = (Get-FileHash -LiteralPath $engDst -Algorithm SHA256 -ErrorAction Stop).Hash
        $hSrc = (Get-FileHash -LiteralPath $pkgEng -Algorithm SHA256 -ErrorAction Stop).Hash
        if ($hDst -eq $hSrc) { $engineSame = $true }
    } catch { }
}
if ($engineSame) {
    Write-Host '[engine] existing WinBioPlugins\GoodixFodEngine.dll is identical (SHA256 match); skipping copy.' -ForegroundColor DarkGray
} else {
    $copied = $false
    try {
        Copy-Item -LiteralPath $pkgEng -Destination $engDst -Force -ErrorAction Stop
        $copied = $true
    } catch {
        Write-Host "[engine] copy failed: $($_.Exception.Message); trying rename+replace..." -ForegroundColor DarkGray
        Remove-Item -LiteralPath $engineOld -Force -ErrorAction SilentlyContinue
        try { Move-Item -LiteralPath $engDst -Destination $engineOld -Force -ErrorAction Stop } catch { }
        try {
            Copy-Item -LiteralPath $pkgEng -Destination $engDst -Force -ErrorAction Stop
            $copied = $true
        } catch {
            Write-Warning "Could not replace the in-use engine DLL: $($_.Exception.Message)"
            Write-Warning 'The PnP driver install below will still try to place GoodixFodEngine.dll via the INF.'
        }
    }
    if ($copied) {
        Write-Host ("[engine] {0} ({1} B, sha256 {2})" -f $engDst, (Get-Item -LiteralPath $engDst).Length, (Get-FileHash -LiteralPath $engDst -Algorithm SHA256).Hash)
    }
}

# ---------------------------------------------------------------------------
# 5) add the signed driver package, create ROOT\GOODIX_FOD, bind/update driver
# ---------------------------------------------------------------------------
Section 'Adding the GoodixFod driver package'
$addRes = Invoke-NativeCapture -FilePath 'pnputil.exe' -Arguments @('/add-driver', $inf, '/install')
$addOut = $addRes.Output
$addRc = $addRes.ExitCode
if ($addOut.Trim()) { Write-Host (($addOut.Trim()) -replace "`r", '') }
if ($addRc -eq 259) {
    # pnputil returns 259 (ERROR_NO_MORE_ITEMS) when no new package was added
    # because this exact package is already in the driver store.  Continue so
    # the device can still be updated/restarted below.
    Write-Host '[fp] driver package already in the driver store (pnputil exit 259); continuing with the device update.' -ForegroundColor DarkGray
} elseif ($addRc -ne 0) {
    throw "pnputil /add-driver failed (exit $addRc). Check the catalog signature and test signing."
}

Section 'Creating ROOT\GOODIX_FOD device node'
$existing = @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains $hwid }) | Select-Object -First 1
if ($existing) {
    Write-Host "[fp] device already present: $($existing.InstanceId)" -ForegroundColor DarkGray
} else {
    $devSrc = @'
using System;
using System.Runtime.InteropServices;
public class GoodixFodDevice {
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid ClassGuid, IntPtr hwndParent);
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern bool SetupDiCreateDeviceInfo(IntPtr DeviceInfoSet, string DeviceName, ref Guid ClassGuid, string DeviceDescription, IntPtr hwndParent, uint CreationFlags, ref SP_DEVINFO_DATA DeviceInfoData);
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern bool SetupDiSetDeviceRegistryProperty(IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData, uint Property, byte[] PropertyBuffer, uint PropertyBufferSize);
  [DllImport("setupapi.dll", SetLastError=true)]
  public static extern bool SetupDiCallClassInstaller(uint InstallFunction, IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData);
  [DllImport("setupapi.dll", SetLastError=true)]
  public static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);
  [StructLayout(LayoutKind.Sequential)]
  public struct SP_DEVINFO_DATA { public uint cbSize; public Guid ClassGuid; public uint DevInst; public IntPtr Reserved; }
  public static void Create(string hwId) {
    Guid cls = new Guid("53D29EF7-377C-4D14-864B-EB3A85769359");
    IntPtr set = SetupDiCreateDeviceInfoList(ref cls, IntPtr.Zero);
    if (set == IntPtr.Zero || set == new IntPtr(-1)) throw new System.ComponentModel.Win32Exception();
    var data = new SP_DEVINFO_DATA(); data.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
    if (!SetupDiCreateDeviceInfo(set, "Biometric", ref cls, "Redmi K60 Pro Goodix FOD Fingerprint Sensor (Socrates)", IntPtr.Zero, 1, ref data))
      throw new System.ComponentModel.Win32Exception();
    byte[] bytes = System.Text.Encoding.Unicode.GetBytes(hwId + "\0\0");
    if (!SetupDiSetDeviceRegistryProperty(set, ref data, 1, bytes, (uint)bytes.Length))
      throw new System.ComponentModel.Win32Exception();
    if (!SetupDiCallClassInstaller(0x19, set, ref data))
      throw new System.ComponentModel.Win32Exception();
    SetupDiDestroyDeviceInfoList(set);
  }
}
'@
    try {
        if (-not ('GoodixFodDevice' -as [type])) { Add-Type -TypeDefinition $devSrc -ErrorAction Stop }
    } catch {
        if (-not ('GoodixFodDevice' -as [type])) { throw "Add-Type failed: $($_.Exception.Message)" }
    }
    try { [GoodixFodDevice]::Create($hwid) } catch { throw "Creating the device node failed: $($_.Exception.Message)" }
    $null = Invoke-NativeCapture -FilePath 'pnputil.exe' -Arguments @('/scan-devices')
}

Section 'Binding the driver package to the device'
$bindRes = Invoke-NativeCapture -FilePath 'pnputil.exe' -Arguments @('/add-driver', $inf, '/install')
$bindOut = $bindRes.Output
if ($bindOut.Trim()) { Write-Host (($bindOut.Trim()) -replace "`r", '') -ForegroundColor DarkGray }

$newDevSrc = @'
using System;
using System.Runtime.InteropServices;
public static class GoodixFodNewDev {
  [DllImport("newdev.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwndParent, string HardwareId, string FullInfPath, uint InstallFlags, out bool bRebootRequired);
}
'@
try {
    if (-not ('GoodixFodNewDev' -as [type])) { Add-Type -TypeDefinition $newDevSrc -ErrorAction Stop }
} catch { }
$reboot = $false
$ok = $false
try {
    $ok = [GoodixFodNewDev]::UpdateDriverForPlugAndPlayDevicesW([IntPtr]::Zero, $hwid, $inf, 1, [ref]$reboot)
    $lerr = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
    Write-Host ("[fp] UpdateDriverForPlugAndPlayDevices -> {0} (reboot={1}, win32={2})" -f $ok, $reboot, $lerr) -ForegroundColor DarkGray
    if (-not $ok) {
        if ($lerr -eq 1072) {
            Write-Warning 'Win32 error 1072 (0x430): the service is marked for deletion; reboot Windows and run the installer again.'
        } else {
            Write-Warning "UpdateDriverForPlugAndPlayDevices failed (win32=$lerr); the device may still be started by PnP."
        }
    }
    if ($reboot) {
        Write-Warning 'Windows reports a reboot is required to finish the driver update.'
    }
} catch {
    Write-Warning "UpdateDriverForPlugAndPlayDevices threw: $($_.Exception.Message)"
}

Start-Sleep -Milliseconds 800
$dNow = Get-PnpDevice -Class Biometric -ErrorAction SilentlyContinue |
    Where-Object { $_.HardwareID -contains $hwid } | Select-Object -First 1
if ($dNow) {
    $null = Invoke-NativeCapture -FilePath 'pnputil.exe' -Arguments @('/scan-devices')
    $rstRes = Invoke-NativeCapture -FilePath 'pnputil.exe' -Arguments @('/restart-device', $dNow.InstanceId)
    if ($rstRes.Output.Trim()) { Write-Host (($rstRes.Output.Trim()) -replace "`r", '') }
    if ($dNow.Status -eq 'Error' -or $dNow.Problem -eq 22) {
        try { Enable-PnpDevice -InstanceId $dNow.InstanceId -Confirm:$false -ErrorAction SilentlyContinue } catch { }
    }
}

Section 'Waiting for the device to start'
$dev = $null
for ($i = 0; $i -lt 40; $i++) {
    Start-Sleep -Milliseconds 500
    $dev = Get-PnpDevice -Class Biometric -ErrorAction SilentlyContinue |
        Where-Object { $_.HardwareID -contains $hwid } | Select-Object -First 1
    if ($dev -and $dev.Status -eq 'OK') { break }
}

Section 'Starting Windows Biometric Service'
$wsRes = Invoke-NativeCapture -FilePath 'net.exe' -Arguments @('start', 'WbioSrvc')
if ($wsRes.Output.Trim()) { Write-Host (($wsRes.Output.Trim()) -replace "`r", '') }
Start-Sleep -Seconds 2

# ---------------------------------------------------------------------------
# 6) overlay service
# ---------------------------------------------------------------------------
Section 'Installing GoodixFodOverlay service'
New-Item -ItemType Directory -Force -Path $overlayDir | Out-Null
try {
    Copy-Item -LiteralPath $pkgOvl -Destination $overlayDst -Force -ErrorAction Stop
} catch {
    Get-Process -Name $overlaySvc -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 500
    $oldOverlay = "$overlayDst.old"
    Remove-Item -LiteralPath $oldOverlay -Force -ErrorAction SilentlyContinue
    try { Move-Item -LiteralPath $overlayDst -Destination $oldOverlay -Force -ErrorAction SilentlyContinue } catch { }
    Copy-Item -LiteralPath $pkgOvl -Destination $overlayDst -Force -ErrorAction Stop
}
$overlayBin = '"' + $overlayDst + '" --service'
$ovSvc0 = Get-Service -Name $overlaySvc -ErrorAction SilentlyContinue
if (-not $ovSvc0) {
    New-Service -Name $overlaySvc -BinaryPathName $overlayBin -DisplayName 'Goodix FOD illumination overlay' -StartupType Automatic | Out-Null
    Start-Sleep -Milliseconds 500
} else {
    Set-ItemProperty -Path "HKLM:\SYSTEM\CurrentControlSet\Services\$overlaySvc" -Name ImagePath -Value $overlayBin -ErrorAction SilentlyContinue
    Set-Service -Name $overlaySvc -StartupType Automatic -ErrorAction SilentlyContinue
}
$ovStart = Invoke-NativeCapture -FilePath 'sc.exe' -Arguments @('start', $overlaySvc)
if ($ovStart.Output.Trim()) { Write-Host (($ovStart.Output.Trim()) -replace "`r", '') }
Start-Sleep -Seconds 1
$ovSvc = Get-Service -Name $overlaySvc -ErrorAction SilentlyContinue
if ($ovSvc -and $ovSvc.Status -eq 'Running') {
    Write-Host "[overlay] $overlayDst ($((Get-Item -LiteralPath $overlayDst).Length) B), service Running" -ForegroundColor Green
} else {
    Write-Warning "Overlay service $overlaySvc is not running; check $fodLog."
}

# ---------------------------------------------------------------------------
# 7) verification
# ---------------------------------------------------------------------------
Section 'Verification'
$svc = Get-Service -Name WbioSrvc -ErrorAction SilentlyContinue
$dev = Get-PnpDevice -Class Biometric -ErrorAction SilentlyContinue |
    Where-Object { $_.HardwareID -contains $hwid } | Select-Object -First 1
if ($dev) {
    Write-Host ("Device : {0}" -f $dev.FriendlyName)
    Write-Host ("         InstanceId={0}  Status={1}  Problem={2}  Class={3}" -f $dev.InstanceId, $dev.Status, $dev.Problem, $dev.Class)
    try {
        $svcProp = Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName 'DEVPKEY_Device_Service' -ErrorAction Stop
        Write-Host ("         Service={0}" -f $svcProp.Data)
    } catch { }
    $cfgKey = "HKLM:\SYSTEM\CurrentControlSet\Enum\$($dev.InstanceId)\Device Parameters\WinBio\Configurations\0"
    if (Test-Path -LiteralPath $cfgKey) {
        $cfg = Get-ItemProperty -LiteralPath $cfgKey -ErrorAction SilentlyContinue
        Write-Host ("         WinBio config: Engine={0} DatabaseId={1} SystemSensor={2}" -f $cfg.EngineAdapterBinary, $cfg.DatabaseId, $cfg.SystemSensor)
    }
} else {
    Write-Warning 'ROOT\GOODIX_FOD biometric device NOT found.'
}
Write-Host ("Service: WbioSrvc = {0}" -f $(if ($svc) { $svc.Status } else { 'missing' }))
Write-Host ("Engine : {0} exists={1}" -f $engDst, (Test-Path -LiteralPath $engDst))
Write-Host ("Overlay: {0} exists={1}" -f $overlayDst, (Test-Path -LiteralPath $overlayDst))
$ovSvc2 = Get-Service -Name $overlaySvc -ErrorAction SilentlyContinue
Write-Host ("Overlay service: {0} = {1}" -f $overlaySvc, $(if ($ovSvc2) { $ovSvc2.Status } else { 'missing' }))
Write-Host ("WBF DB : {0} exists={1}" -f $dbGuid, (Test-Path -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Services\WbioSrvc\Databases\$dbGuid"))

Write-Host ''
Write-Host 'Recent Microsoft-Windows-Biometrics/Operational events:' -ForegroundColor Cyan
Get-WinEvent -LogName 'Microsoft-Windows-Biometrics/Operational' -MaxEvents 8 -ErrorAction SilentlyContinue |
    ForEach-Object { Write-Host ("  [Wbio {0}] {1}" -f $_.Id, ($_.Message -replace "`r?`n", ' ')) -ForegroundColor DarkGray }

if (Test-Path -LiteralPath $log) {
    Write-Host ''
    Write-Host "===== WBDI lines in $log (last 20) =====" -ForegroundColor Cyan
    Get-Content -LiteralPath $log | Select-String -Pattern 'WBDI|GoodixFod' | Select-Object -Last 20 |
        ForEach-Object { Write-Host $_.Line }
} else {
    Write-Warning "driver log not found: $log (the driver has not started yet?)"
}
if (Test-Path -LiteralPath $fodLog) {
    Write-Host ''
    Write-Host "===== FOD overlay log (last 10 lines) =====" -ForegroundColor Cyan
    Get-Content -LiteralPath $fodLog -Tail 10 | ForEach-Object { Write-Host $_ }
}

if (-not $dev -or $dev.Status -ne 'OK') {
    throw 'GoodixFod fingerprint device did not come up cleanly; see the verification output above.'
}
Write-Host ''
Write-Host '[OK] GoodixFod Windows Hello fingerprint stack installed.' -ForegroundColor Green
Write-Host '     Test: Settings > Accounts > Sign-in options > Fingerprint recognition (Windows Hello) > Set up.'
Write-Host '     While waiting a dark target ring appears; the white spot is lit only while the finger is down.'
Write-Host '     Hold ~1 s, lift completely, press again for each sample.'
