# SPDX-License-Identifier: BSD-2-Clause-Patent
# socrates_modem_ctl.ps1 - User-mode IOCTL client for resident SocratesModem.sys
param(
    [Parameter(Position=0)]
    [ValidateSet('status', 'qmi', 'wds-start', 'wds-settings', 'wda-fmt', 'ipa-init', 'op-mode')]
    [string]$Command = 'status',

    [Parameter(Position=1)]
    [string]$Arg1 = '',

    [Parameter(Position=2)]
    [string]$Arg2 = '',

    [Parameter(Position=3)]
    [string]$Arg3 = ''
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

public static class SocratesModemNative {
    public const uint GENERIC_READ = 0x80000000u;
    public const uint GENERIC_WRITE = 0x40000000u;
    public const uint FILE_SHARE_READ = 1u;
    public const uint FILE_SHARE_WRITE = 2u;
    public const uint OPEN_EXISTING = 3u;

    public const uint IOCTL_GET_STATUS  = (0x8055u << 16) | (0x801u << 2);
    public const uint IOCTL_QMI_XFER    = (0x8055u << 16) | (0x802u << 2);
    public const uint IOCTL_SET_OP_MODE = (0x8055u << 16) | (0x803u << 2);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr CreateFileW(
        string lpFileName, uint dwDesiredAccess, uint dwShareMode,
        IntPtr lpSecurityAttributes, uint dwCreationDisposition,
        uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool DeviceIoControl(
        IntPtr hDevice, uint dwIoControlCode,
        byte[] lpInBuffer, uint nInBufferSize,
        byte[] lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr hObject);
}
"@

function Open-ModemHandle {
    $h = [SocratesModemNative]::CreateFileW(
        '\\.\SocratesModem',
        ([SocratesModemNative]::GENERIC_READ -bor [SocratesModemNative]::GENERIC_WRITE),
        ([SocratesModemNative]::FILE_SHARE_READ -bor [SocratesModemNative]::FILE_SHARE_WRITE),
        [IntPtr]::Zero,
        [SocratesModemNative]::OPEN_EXISTING,
        0,
        [IntPtr]::Zero
    )
    if ($h -eq [IntPtr]::new(-1) -or $h -eq [IntPtr]::Zero) {
        $err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        throw "CreateFileW(\\.\SocratesModem) failed: Win32 error $err"
    }
    return $h
}

function Invoke-ModemQmi {
    param(
        [IntPtr]$Handle,
        [uint32]$SvcId,
        [uint16]$MsgId,
        [byte[]]$TlvBytes = @(),
        [uint32]$TimeoutMs = 4000
    )
    # Build raw QMI request: ctl=0x00, txn=0x0001 (driver overrides txn), msg_id, len, TLVs
    $qmiLen = 7 + $TlvBytes.Length
    $buf = New-Object byte[] (20 + 1024)
    [BitConverter]::GetBytes([uint32]$SvcId).CopyTo($buf, 0)
    [BitConverter]::GetBytes([uint32]$TimeoutMs).CopyTo($buf, 4)
    [BitConverter]::GetBytes([uint32]$qmiLen).CopyTo($buf, 8)
    [BitConverter]::GetBytes([uint32]0).CopyTo($buf, 12)
    [BitConverter]::GetBytes([uint32]0).CopyTo($buf, 16)
    $buf[20] = 0x00
    $buf[21] = 0x01
    $buf[22] = 0x00
    [BitConverter]::GetBytes([uint16]$MsgId).CopyTo($buf, 23)
    [BitConverter]::GetBytes([uint16]$TlvBytes.Length).CopyTo($buf, 25)
    if ($TlvBytes.Length -gt 0) {
        [Array]::Copy($TlvBytes, 0, $buf, 27, $TlvBytes.Length)
    }

    $outBuf = New-Object byte[] $buf.Length
    [uint32]$retBytes = 0
    $ok = [SocratesModemNative]::DeviceIoControl(
        $Handle, [SocratesModemNative]::IOCTL_QMI_XFER,
        $buf, [uint32]$buf.Length,
        $outBuf, [uint32]$outBuf.Length,
        [ref]$retBytes, [IntPtr]::Zero
    )
    if (-not $ok) {
        $err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        throw "IOCTL_QMI_XFER failed: Win32 error $err"
    }
    $rxLen = [BitConverter]::ToUInt32($outBuf, 12)
    $st = [BitConverter]::ToUInt32($outBuf, 16)
    $resp = New-Object byte[] $rxLen
    if ($rxLen -gt 0) {
        [Array]::Copy($outBuf, 20, $resp, 0, $rxLen)
    }
    return [PSCustomObject]@{
        Status = $st
        RxLen  = $rxLen
        Raw    = $resp
    }
}

function Parse-QmiTlvs {
    param([byte[]]$Raw)
    if ($Raw.Length -lt 7) { return @() }
    $ctl = $Raw[0]
    $txn = [BitConverter]::ToUInt16($Raw, 1)
    $mid = [BitConverter]::ToUInt16($Raw, 3)
    $len = [BitConverter]::ToUInt16($Raw, 5)
    $off = 7
    $end = [Math]::Min($Raw.Length, 7 + $len)
    $list = @()
    while ($off + 3 -le $end) {
        $t = $Raw[$off]
        $l = [BitConverter]::ToUInt16($Raw, $off + 1)
        $off += 3
        if ($off + $l -gt $end) { break }
        $v = New-Object byte[] $l
        if ($l -gt 0) { [Array]::Copy($Raw, $off, $v, 0, $l) }
        $off += $l
        $list += [PSCustomObject]@{ Type = $t; Len = $l; Value = $v }
    }
    return [PSCustomObject]@{ Ctl = $ctl; Txn = $txn; MsgId = $mid; Tlvs = $list }
}

function Format-Hex {
    param([byte[]]$Bytes)
    if ($null -eq $Bytes -or $Bytes.Length -eq 0) { return '' }
    return ([BitConverter]::ToString($Bytes) -replace '-', ' ')
}

function Parse-Hex {
    param([string]$Hex)
    $clean = $Hex -replace '[^0-9A-Fa-f]', ''
    if ($clean.Length -eq 0) { return [byte[]]@() }
    if (($clean.Length % 2) -ne 0) { throw "Odd hex length: $Hex" }
    $b = New-Object byte[] ($clean.Length / 2)
    for ($i = 0; $i -lt $b.Length; $i++) {
        $b[$i] = [Convert]::ToByte($clean.Substring($i * 2, 2), 16)
    }
    return $b
}

$h = Open-ModemHandle
try {
    switch ($Command) {
        'status' {
            $outBuf = New-Object byte[] 512
            [uint32]$retBytes = 0
            $ok = [SocratesModemNative]::DeviceIoControl(
                $h, [SocratesModemNative]::IOCTL_GET_STATUS,
                $null, 0, $outBuf, [uint32]$outBuf.Length,
                [ref]$retBytes, [IntPtr]::Zero
            )
            if (-not $ok) {
                $err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
                throw "IOCTL_GET_STATUS failed: Win32 error $err"
            }
            $u = { param($o) [BitConverter]::ToUInt32($outBuf, $o) }
            $i = { param($o) [BitConverter]::ToInt32($outBuf, $o) }
            $stateNames = @('BOOTING', 'ONLINE', 'REGISTERED', 'ERROR', 'STOPPING')
            $stIdx = & $u 4
            $stStr = if ($stIdx -lt $stateNames.Length) { $stateNames[$stIdx] } else { "$stIdx" }
            $dmsRev = ([System.Text.Encoding]::ASCII.GetString($outBuf, 136, 96)).Split([char]0)[0]
            $homeNet = ([System.Text.Encoding]::ASCII.GetString($outBuf, 232, 48)).Split([char]0)[0]

            Write-Output ("STATE      : {0} ({1}) fail={2} uptime={3} ms" -f $stIdx, $stStr, (& $u 8), (& $u 12))
            Write-Output ("TRANSPORT  : glink_irq={0} smp2p_irq={1} qrtr_rx={2} qrtr_tx={3} svcs={4} coreMask=0x{5:X2}" -f (& $u 16), (& $u 20), (& $u 24), (& $u 28), (& $u 56), (& $u 60))
            Write-Output ("SERVERS    : rmtfs={0}/{1} (rd={2} wr={3}) tftp={4} servloc={5}" -f (& $u 32), (& $u 36), (& $u 40), (& $u 44), (& $u 48), (& $u 52))
            Write-Output ("DMS        : op_mode={0} rev='{1}'" -f (& $u 64), $dmsRev)
            Write-Output ("UIM        : slots={0} active_slot={1} gw_pri=0x{2:X4} card={3} app_type={4} app_state={5}" -f (& $u 68), (& $u 76), (& $u 72), (& $u 80), (& $u 84), (& $u 88))
            Write-Output ("NAS        : reg={0} cs={1} ps={2} rat={3} plmn={4}/{5} home='{6}'" -f (& $u 92), (& $u 96), (& $u 100), (& $u 104), (& $u 108), (& $u 112), $homeNet)
            Write-Output ("RF         : band={0} arfcn={1} rsrp={2} dBm rsrq={3} dB snr={4:F1} dB" -f (& $u 116), (& $u 120), (& $i 124), (& $i 128), ((& $i 132) / 10.0))
        }
        'op-mode' {
            $mode = [uint32]$Arg1
            $inBuf = [BitConverter]::GetBytes($mode)
            [uint32]$retBytes = 0
            $ok = [SocratesModemNative]::DeviceIoControl(
                $h, [SocratesModemNative]::IOCTL_SET_OP_MODE,
                $inBuf, 4, $null, 0, [ref]$retBytes, [IntPtr]::Zero
            )
            Write-Output "SET_OP_MODE($mode) ok=$ok"
        }
        'qmi' {
            $svc = [uint32]$Arg1
            $mid = [Convert]::ToUInt16($Arg2, 16)
            $tlvs = Parse-Hex $Arg3
            $r = Invoke-ModemQmi -Handle $h -SvcId $svc -MsgId $mid -TlvBytes $tlvs
            Write-Output ("QMI svc={0} msg=0x{1:X4} -> status={2} rx_len={3}" -f $svc, $mid, $r.Status, $r.RxLen)
            if ($r.RxLen -gt 0) {
                $p = Parse-QmiTlvs $r.Raw
                Write-Output ("  ctl=0x{0:X2} txn=0x{1:X4} msg=0x{2:X4}" -f $p.Ctl, $p.Txn, $p.MsgId)
                foreach ($t in $p.Tlvs) {
                    Write-Output ("  TLV 0x{0:X2} len={1}: {2}" -f $t.Type, $t.Len, (Format-Hex $t.Value))
                }
            }
        }
        'wds-start' {
            $apn = if ($Arg1 -ne '') { $Arg1 } else { '3gnet' }
            $apnBytes = [System.Text.Encoding]::ASCII.GetBytes($apn)
            # TLV 0x14: APN name, TLV 0x19: IP family pref = 4 (IPv4)
            $tlvs = New-Object System.Collections.Generic.List[byte]
            $tlvs.Add(0x14)
            $tlvs.Add([byte]($apnBytes.Length -band 0xFF))
            $tlvs.Add([byte](($apnBytes.Length -shr 8) -band 0xFF))
            $tlvs.AddRange($apnBytes)
            $tlvs.Add(0x19); $tlvs.Add(0x01); $tlvs.Add(0x00); $tlvs.Add(0x04)
            $r = Invoke-ModemQmi -Handle $h -SvcId 1 -MsgId 0x0020 -TlvBytes $tlvs.ToArray() -TimeoutMs 10000
            Write-Output ("WDS_START_NETWORK_INTERFACE(apn='{0}') -> status={1} rx_len={2}" -f $apn, $r.Status, $r.RxLen)
            if ($r.RxLen -gt 0) {
                $p = Parse-QmiTlvs $r.Raw
                foreach ($t in $p.Tlvs) {
                    $extra = ''
                    if ($t.Type -eq 0x02 -and $t.Len -ge 4) {
                        $extra = " (res=$([BitConverter]::ToUInt16($t.Value,0)) err=$([BitConverter]::ToUInt16($t.Value,2)))"
                    } elseif ($t.Type -eq 0x01 -and $t.Len -ge 4) {
                        $extra = (" (pkt_handle=0x{0:X8})" -f [BitConverter]::ToUInt32($t.Value, 0))
                    } elseif ($t.Type -eq 0x10 -and $t.Len -ge 2) {
                        $extra = " (call_end_reason=$([BitConverter]::ToUInt16($t.Value,0)))"
                    } elseif ($t.Type -eq 0x11 -and $t.Len -ge 4) {
                        $extra = " (verbose_type=$([BitConverter]::ToUInt16($t.Value,0)) reason=$([BitConverter]::ToUInt16($t.Value,2)))"
                    }
                    Write-Output ("  TLV 0x{0:X2} len={1}: {2}{3}" -f $t.Type, $t.Len, (Format-Hex $t.Value), $extra)
                }
            }
        }
        'wds-settings' {
            # QMI_WDS_GET_CURRENT_SETTINGS (0x002D), TLV 0x10 requested_settings mask = 0x00001F3F (IPv4, DNS, GW, subnet, MTU)
            $tlvs = [byte[]]@(0x10, 0x04, 0x00, 0x3F, 0x1F, 0x00, 0x00)
            $r = Invoke-ModemQmi -Handle $h -SvcId 1 -MsgId 0x002D -TlvBytes $tlvs
            Write-Output ("WDS_GET_CURRENT_SETTINGS -> status={0} rx_len={1}" -f $r.Status, $r.RxLen)
            if ($r.RxLen -gt 0) {
                $p = Parse-QmiTlvs $r.Raw
                foreach ($t in $p.Tlvs) {
                    $extra = ''
                    if (($t.Type -in 0x15, 0x16, 0x1E, 0x20, 0x21) -and $t.Len -eq 4) {
                        $ip = "{0}.{1}.{2}.{3}" -f $t.Value[3], $t.Value[2], $t.Value[1], $t.Value[0]
                        $extra = " ($ip)"
                    } elseif ($t.Type -eq 0x29 -and $t.Len -eq 4) {
                        $extra = " (MTU=$([BitConverter]::ToUInt32($t.Value,0)))"
                    }
                    Write-Output ("  TLV 0x{0:X2} len={1}: {2}{3}" -f $t.Type, $t.Len, (Format-Hex $t.Value), $extra)
                }
            }
        }
    }
} finally {
    [void][SocratesModemNative]::CloseHandle($h)
}
