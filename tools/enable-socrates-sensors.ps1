#Requires -RunAsAdministrator
<#
  enable-socrates-sensors.ps1  (Redmi K60 Pro / socrates, Windows 11 ARM64)

  Enables the Socrates-specific QcomSensors driver (SharedADSP-ALS+Accel-IPC):
    - its INF matches both ROOT\QcomSensors and ACPI\SHNG0004;
    - the v0.7 SSDT keeps SNS0 (ACPI\SHNG0004) disabled (_STA=0), so pnputil never
      creates a device and the service stays Stopped;
    - this driver consumes QcomAudio's \Callback\WinShengAlsLux / WinShengAccel
      without requiring ACPI MMIO/interrupt resources, so a ROOT-enumerated device
      activates ALS + 3D accelerometer auto-rotation with no UEFI/ACPI change.

  Usage (elevated PowerShell):
    .\enable-socrates-sensors.ps1 -InfPath C:\WoA-socrates\drivers\QcomSensors\QcomSensors.inf
#>
param(
    [string]$InfPath = '',
    [switch]$SkipPnpUtil
)

$ErrorActionPreference = 'Stop'

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    return (New-Object Security.Principal.WindowsPrincipal($id)).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
}
if (-not (Test-Admin)) { throw 'Please run this from an elevated (Administrator) PowerShell.' }

if (-not $InfPath) {
    $cands = @(
        (Join-Path $PSScriptRoot 'QcomSensors.inf'),
        (Join-Path (Split-Path -Parent $PSScriptRoot) 'drivers\QcomSensors\QcomSensors.inf'),
        'C:\WoA-socrates\drivers\QcomSensors\QcomSensors.inf'
    )
    foreach ($c in $cands) { if (Test-Path -LiteralPath $c) { $InfPath = $c; break } }
}
if (-not $InfPath -or -not (Test-Path -LiteralPath $InfPath)) {
    throw 'QcomSensors.inf not found. Pass -InfPath <path to drivers\QcomSensors\QcomSensors.inf>.'
}
$InfPath = (Resolve-Path -LiteralPath $InfPath).Path
if (-not (Select-String -LiteralPath $InfPath -SimpleMatch -Pattern 'ROOT\QcomSensors' -Quiet)) {
    Write-Warning "This INF has no ROOT\QcomSensors model; expected the socrates QcomSensors.inf."
}

Write-Host "[1/3] staging $InfPath in the driver store ..."
if (-not $SkipPnpUtil) {
    & pnputil.exe /add-driver "$InfPath" /install | Out-Host
}

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class SocratesRootDevice
{
    [StructLayout(LayoutKind.Sequential)]
    public struct SP_DEVINFO_DATA
    {
        public uint cbSize;
        public Guid ClassGuid;
        public uint DevInst;
        public IntPtr Reserved;
    }

    private static readonly Guid GUID_DEVCLASS_HIDCLASS = new Guid("745a17a0-74d3-11d0-b6fe-00a0c90f57da");
    private const uint DICD_GENERATE_ID = 0x00000001u;
    private const uint SPDRP_HARDWAREID = 0x00000001u;
    private const uint DIF_REGISTERDEVICE = 0x00000019u;
    private const uint INSTALLFLAG_FORCE = 0x00000001u;
    private const uint DIGCF_PRESENT = 0x00000002u;

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid ClassGuid, IntPtr hwndParent);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr SetupDiGetClassDevsW(ref Guid ClassGuid, string Enumerator, IntPtr hwndParent, uint Flags);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiEnumDeviceInfo(IntPtr DeviceInfoSet, uint MemberIndex, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiGetDeviceRegistryPropertyW(IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData,
        uint Property, out uint PropertyRegDataType, byte[] PropertyBuffer, uint PropertyBufferSize, out uint RequiredSize);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiCreateDeviceInfoW(IntPtr DeviceInfoSet, string DeviceName, ref Guid ClassGuid,
        string DeviceDescription, IntPtr hwndParent, uint CreationFlags, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData,
        uint Property, byte[] PropertyBuffer, uint PropertyBufferSize);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiCallClassInstaller(uint InstallFunction, IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);

    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwndParent, string HardwareId,
        string FullInfPath, uint InstallFlags, out bool bRebootRequired);

    private static bool DeviceExists(string hwid)
    {
        Guid g = GUID_DEVCLASS_HIDCLASS;
        IntPtr set = SetupDiGetClassDevsW(ref g, "ROOT", IntPtr.Zero, DIGCF_PRESENT);
        if (set == IntPtr.Zero || set == new IntPtr(-1)) return false;
        try {
            SP_DEVINFO_DATA d = new SP_DEVINFO_DATA();
            d.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
            byte[] buf = new byte[1024];
            for (uint i = 0; SetupDiEnumDeviceInfo(set, i, ref d); i++) {
                uint rt, need;
                if (SetupDiGetDeviceRegistryPropertyW(set, ref d, SPDRP_HARDWAREID, out rt, buf, (uint)buf.Length, out need)) {
                    string s = Encoding.Unicode.GetString(buf, 0, (int)Math.Min(need, (uint)buf.Length));
                    if (s.IndexOf(hwid, StringComparison.OrdinalIgnoreCase) >= 0) return true;
                }
            }
        } finally { SetupDiDestroyDeviceInfoList(set); }
        return false;
    }

    public static string Ensure(string hwid, string deviceName, string description, string infPath)
    {
        bool created = false;
        if (!DeviceExists(hwid)) {
            Guid g = GUID_DEVCLASS_HIDCLASS;
            IntPtr set = SetupDiCreateDeviceInfoList(ref g, IntPtr.Zero);
            if (set == IntPtr.Zero || set == new IntPtr(-1))
                throw new Exception("SetupDiCreateDeviceInfoList failed, Win32=" + Marshal.GetLastWin32Error());
            try {
                SP_DEVINFO_DATA d = new SP_DEVINFO_DATA();
                d.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
                if (!SetupDiCreateDeviceInfoW(set, deviceName, ref g, description, IntPtr.Zero, DICD_GENERATE_ID, ref d))
                    throw new Exception("SetupDiCreateDeviceInfoW failed, Win32=" + Marshal.GetLastWin32Error());
                byte[] hw = Encoding.Unicode.GetBytes(hwid + "\0\0");
                if (!SetupDiSetDeviceRegistryPropertyW(set, ref d, SPDRP_HARDWAREID, hw, (uint)hw.Length))
                    throw new Exception("SetupDiSetDeviceRegistryPropertyW failed, Win32=" + Marshal.GetLastWin32Error());
                if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, ref d))
                    throw new Exception("SetupDiCallClassInstaller(DIF_REGISTERDEVICE) failed, Win32=" + Marshal.GetLastWin32Error());
                created = true;
            } finally { SetupDiDestroyDeviceInfoList(set); }
        }
        bool reboot;
        if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hwid, infPath, INSTALLFLAG_FORCE, out reboot))
            throw new Exception("UpdateDriverForPlugAndPlayDevicesW failed, Win32=" + Marshal.GetLastWin32Error());
        return (created ? "created" : "already-existed") + ", reboot=" + (reboot ? "yes" : "no");
    }
}
'@

Write-Host '[2/3] creating ROOT\QcomSensors and binding QcomSensors.sys ...'
$res = [SocratesRootDevice]::Ensure('ROOT\QcomSensors', 'QcomSensors', 'Redmi K60 Pro SSC Sensor Hub', $InfPath)
Write-Host "    $res"

Start-Sleep -Seconds 3
Write-Host '[3/3] devices / logs:'
Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
  Where-Object { $_.InstanceId -like 'ROOT\QcomSensors*' -or $_.FriendlyName -match 'Sensor|Orientation|Accelerometer|Light' } |
  Select-Object Status, Class, FriendlyName, InstanceId | Format-Table -AutoSize | Out-Host
if (Test-Path 'C:\Users\Public\winsheng_sensors.log') {
    Write-Host '--- winsheng_sensors.log (tail) ---'
    Get-Content 'C:\Users\Public\winsheng_sensors.log' -Tail 20
} else {
    Write-Host '(no C:\Users\Public\winsheng_sensors.log yet -- reboot and check again)'
}
if (Test-Path 'C:\Users\Public\qcom_audio.log') {
    Write-Host '--- qcom_audio.log sensor lines ---'
    Select-String -Path 'C:\Users\Public\qcom_audio.log' -Pattern '\[SNS\]|\[ALS\]|\[ACCEL\]' |
      Select-Object -Last 12 | ForEach-Object { $_.Line }
}
