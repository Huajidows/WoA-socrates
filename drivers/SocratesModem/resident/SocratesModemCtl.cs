// SPDX-License-Identifier: BSD-2-Clause-Patent
// SocratesModemCtl.cs - User-mode IOCTL CLI for resident SocratesModem.sys
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Net.NetworkInformation;
using System.Runtime.InteropServices;
using System.Text;

internal static class SocratesModemCtl
{
    private const uint GENERIC_READ = 0x80000000u;
    private const uint GENERIC_WRITE = 0x40000000u;
    private const uint FILE_SHARE_READ = 1u;
    private const uint FILE_SHARE_WRITE = 2u;
    private const uint OPEN_EXISTING = 3u;

    private const uint IOCTL_GET_STATUS  = (0x8055u << 16) | (0x801u << 2);
    private const uint IOCTL_QMI_XFER    = (0x8055u << 16) | (0x802u << 2);
    private const uint IOCTL_SET_OP_MODE = (0x8055u << 16) | (0x803u << 2);
    private const uint IOCTL_IPA_INIT    = (0x8055u << 16) | (0x804u << 2);
    private const uint IOCTL_DATA_TX     = (0x8055u << 16) | (0x805u << 2);
    private const uint IOCTL_DATA_RX     = (0x8055u << 16) | (0x806u << 2);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateFileW(
        string lpFileName, uint dwDesiredAccess, uint dwShareMode,
        IntPtr lpSecurityAttributes, uint dwCreationDisposition,
        uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DeviceIoControl(
        IntPtr hDevice, uint dwIoControlCode,
        byte[] lpInBuffer, uint nInBufferSize,
        byte[] lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr hObject);

    [StructLayout(LayoutKind.Sequential)]
    private struct SP_DEVINFO_DATA
    {
        public uint cbSize;
        public Guid ClassGuid;
        public uint DevInst;
        public IntPtr Reserved;
    }

    private static readonly Guid GUID_DEVCLASS_NET = new Guid("4d36e972-e325-11ce-bfc1-08002be10318");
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
    private static extern bool SetupDiGetDeviceRegistryPropertyW(
        IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData, uint Property,
        out uint PropertyRegDataType, byte[] PropertyBuffer, uint PropertyBufferSize, out uint RequiredSize);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiCreateDeviceInfoW(
        IntPtr DeviceInfoSet, string DeviceName, ref Guid ClassGuid,
        string DeviceDescription, IntPtr hwndParent, uint CreationFlags, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiSetDeviceRegistryPropertyW(
        IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData, uint Property,
        byte[] PropertyBuffer, uint PropertyBufferSize);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiCallClassInstaller(uint InstallFunction, IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);

    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool UpdateDriverForPlugAndPlayDevicesW(
        IntPtr hwndParent, string HardwareId, string FullInfPath, uint InstallFlags, out bool bRebootRequired);

    private static int CmdInstallNet(string infPath)
    {
        string fullInf = Path.GetFullPath(infPath);
        if (!File.Exists(fullInf))
        {
            Console.WriteLine("ERROR: INF not found: " + fullInf);
            return 1;
        }
        const string hwid = @"ROOT\SocratesNet";
        Guid netGuid = GUID_DEVCLASS_NET;

        // Check if ROOT\SocratesNet already exists
        bool exists = false;
        IntPtr curSet = SetupDiGetClassDevsW(ref netGuid, "ROOT", IntPtr.Zero, DIGCF_PRESENT);
        if (curSet != IntPtr.Zero && curSet != new IntPtr(-1))
        {
            try
            {
                SP_DEVINFO_DATA d = new SP_DEVINFO_DATA();
                d.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
                byte[] buf = new byte[1024];
                for (uint idx = 0; SetupDiEnumDeviceInfo(curSet, idx, ref d); idx++)
                {
                    uint regType, reqSz;
                    if (SetupDiGetDeviceRegistryPropertyW(curSet, ref d, SPDRP_HARDWAREID, out regType, buf, (uint)buf.Length, out reqSz))
                    {
                        string s = Encoding.Unicode.GetString(buf, 0, (int)Math.Min(reqSz, (uint)buf.Length));
                        if (s.IndexOf(hwid, StringComparison.OrdinalIgnoreCase) >= 0)
                        {
                            exists = true;
                            break;
                        }
                    }
                }
            }
            finally { SetupDiDestroyDeviceInfoList(curSet); }
        }

        if (!exists)
        {
            IntPtr devInfo = SetupDiCreateDeviceInfoList(ref netGuid, IntPtr.Zero);
            if (devInfo == IntPtr.Zero || devInfo == new IntPtr(-1))
                throw new Exception("SetupDiCreateDeviceInfoList failed: Win32=" + Marshal.GetLastWin32Error());
            try
            {
                SP_DEVINFO_DATA devData = new SP_DEVINFO_DATA();
                devData.cbSize = (uint)Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
                if (!SetupDiCreateDeviceInfoW(devInfo, "Net", ref netGuid, "Socrates 5G Cellular Adapter", IntPtr.Zero, DICD_GENERATE_ID, ref devData))
                    throw new Exception("SetupDiCreateDeviceInfoW failed: Win32=" + Marshal.GetLastWin32Error());
                byte[] hwidBytes = Encoding.Unicode.GetBytes(hwid + "\0\0");
                if (!SetupDiSetDeviceRegistryPropertyW(devInfo, ref devData, SPDRP_HARDWAREID, hwidBytes, (uint)hwidBytes.Length))
                    throw new Exception("SetupDiSetDeviceRegistryPropertyW failed: Win32=" + Marshal.GetLastWin32Error());
                if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devInfo, ref devData))
                    throw new Exception("SetupDiCallClassInstaller(DIF_REGISTERDEVICE) failed: Win32=" + Marshal.GetLastWin32Error());
                Console.WriteLine("Created root device node: " + hwid);
            }
            finally { SetupDiDestroyDeviceInfoList(devInfo); }
        }
        else
        {
            Console.WriteLine("Root device node already exists: " + hwid);
        }

        bool reboot;
        if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hwid, fullInf, INSTALLFLAG_FORCE, out reboot))
        {
            int err = Marshal.GetLastWin32Error();
            Console.WriteLine("UpdateDriverForPlugAndPlayDevicesW failed: Win32=0x{0:X8} ({0})", err);
            return 1;
        }
        Console.WriteLine("SocratesNet driver installed OK! rebootRequired=" + reboot);
        return 0;
    }

    private static string RunNetsh(string arguments)
    {
        var psi = new ProcessStartInfo("netsh.exe", arguments);
        psi.UseShellExecute = false;
        psi.RedirectStandardOutput = true;
        psi.RedirectStandardError = true;
        using (var p = Process.Start(psi))
        {
            string o = p.StandardOutput.ReadToEnd() + p.StandardError.ReadToEnd();
            p.WaitForExit(10000);
            return o.Trim();
        }
    }

    private static string FindSocratesAdapterName()
    {
        foreach (var ni in NetworkInterface.GetAllNetworkInterfaces())
        {
            string mac = ni.GetPhysicalAddress() != null ? ni.GetPhysicalAddress().ToString() : "";
            if (mac.Equals("02534F430002", StringComparison.OrdinalIgnoreCase) ||
                (ni.Description != null && ni.Description.IndexOf("Socrates 5G", StringComparison.OrdinalIgnoreCase) >= 0))
            {
                return ni.Name;
            }
        }
        return null;
    }

    private static IntPtr OpenModem()
    {
        IntPtr h = CreateFileW(
            @"\\.\SocratesModem",
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            IntPtr.Zero, OPEN_EXISTING, 0, IntPtr.Zero);
        if (h == IntPtr.Zero || h == new IntPtr(-1))
        {
            throw new Exception("CreateFileW(\\\\.\\SocratesModem) failed: Win32=" + Marshal.GetLastWin32Error());
        }
        return h;
    }

    private struct QmiTlv { public byte Type; public byte[] Value; }

    private static byte[] ParseHex(string s)
    {
        var list = new List<byte>();
        string clean = "";
        foreach (char c in s)
        {
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
                clean += c;
        }
        for (int i = 0; i + 1 < clean.Length; i += 2)
            list.Add(Convert.ToByte(clean.Substring(i, 2), 16));
        return list.ToArray();
    }

    private static string HexStr(byte[] b)
    {
        if (b == null || b.Length == 0) return "";
        return BitConverter.ToString(b).Replace("-", " ");
    }

    private static void AddTlv(List<byte> dst, byte type, byte[] val)
    {
        dst.Add(type);
        dst.Add((byte)(val.Length & 0xFF));
        dst.Add((byte)((val.Length >> 8) & 0xFF));
        dst.AddRange(val);
    }

    private static ushort _txnSeq = (ushort)((Environment.TickCount & 0x3FFF) + 1);

    private static byte[] SendQmi(IntPtr h, uint svcId, ushort msgId, byte[] tlvs, uint timeoutMs, out uint status)
    {
        if (tlvs == null) tlvs = new byte[0];
        uint qmiLen = (uint)(7 + tlvs.Length);
        byte[] inBuf = new byte[20 + 1024];
        BitConverter.GetBytes(svcId).CopyTo(inBuf, 0);
        BitConverter.GetBytes(timeoutMs).CopyTo(inBuf, 4);
        BitConverter.GetBytes(qmiLen).CopyTo(inBuf, 8);
        ushort txn = _txnSeq++;
        if (txn == 0) txn = _txnSeq++;
        inBuf[20] = 0x00;
        BitConverter.GetBytes(txn).CopyTo(inBuf, 21);
        BitConverter.GetBytes(msgId).CopyTo(inBuf, 23);
        BitConverter.GetBytes((ushort)tlvs.Length).CopyTo(inBuf, 25);
        if (tlvs.Length > 0) Array.Copy(tlvs, 0, inBuf, 27, tlvs.Length);

        byte[] outBuf = new byte[inBuf.Length];
        uint retBytes;
        if (!DeviceIoControl(h, IOCTL_QMI_XFER, inBuf, (uint)inBuf.Length, outBuf, (uint)outBuf.Length, out retBytes, IntPtr.Zero))
            throw new Exception("IOCTL_QMI_XFER failed: Win32=" + Marshal.GetLastWin32Error());

        uint rxLen = BitConverter.ToUInt32(outBuf, 12);
        status = BitConverter.ToUInt32(outBuf, 16);
        byte[] rx = new byte[rxLen];
        if (rxLen > 0) Array.Copy(outBuf, 20, rx, 0, (int)rxLen);
        return rx;
    }

    private static List<QmiTlv> DecodeTlvs(byte[] raw)
    {
        var list = new List<QmiTlv>();
        if (raw == null || raw.Length < 7) return list;
        int tlen = BitConverter.ToUInt16(raw, 5);
        int end = Math.Min(raw.Length, 7 + tlen);
        int off = 7;
        while (off + 3 <= end)
        {
            byte t = raw[off];
            int l = BitConverter.ToUInt16(raw, off + 1);
            off += 3;
            if (off + l > end) break;
            byte[] v = new byte[l];
            if (l > 0) Array.Copy(raw, off, v, 0, l);
            off += l;
            list.Add(new QmiTlv { Type = t, Value = v });
        }
        return list;
    }

    private static void DumpQmiResp(string label, uint st, byte[] rx)
    {
        Console.WriteLine("{0}: status={1} rx_len={2}", label, st, rx.Length);
        if (rx.Length < 7) return;
        Console.WriteLine("  hdr: ctl=0x{0:X2} txn=0x{1:X4} msg=0x{2:X4}",
            rx[0], BitConverter.ToUInt16(rx, 1), BitConverter.ToUInt16(rx, 3));
        foreach (var t in DecodeTlvs(rx))
        {
            string note = "";
            if (t.Type == 0x02 && t.Value.Length >= 4)
            {
                note = string.Format(" (res={0} err={1})",
                    BitConverter.ToUInt16(t.Value, 0), BitConverter.ToUInt16(t.Value, 2));
            }
            Console.WriteLine("  TLV 0x{0:X2} len={1}: {2}{3}", t.Type, t.Value.Length, HexStr(t.Value), note);
        }
    }

    private static void CmdStatus(IntPtr h)
    {
        byte[] buf = new byte[512];
        uint ret;
        if (!DeviceIoControl(h, IOCTL_GET_STATUS, null, 0, buf, (uint)buf.Length, out ret, IntPtr.Zero))
            throw new Exception("IOCTL_GET_STATUS failed: Win32=" + Marshal.GetLastWin32Error());

        uint st = BitConverter.ToUInt32(buf, 4);
        string[] names = { "BOOTING", "ONLINE", "REGISTERED", "ERROR", "STOPPING" };
        string stName = st < names.Length ? names[st] : st.ToString();
        string dmsRev = Encoding.ASCII.GetString(buf, 136, 96).Split('\0')[0];
        string homeNet = Encoding.ASCII.GetString(buf, 232, 48).Split('\0')[0];

        Console.WriteLine("STATE     : {0} ({1}) fail={2} uptime={3} ms",
            st, stName, BitConverter.ToUInt32(buf, 8), BitConverter.ToUInt32(buf, 12));
        Console.WriteLine("TRANSPORT : glink_irq={0} smp2p_irq={1} qrtr_rx={2} qrtr_tx={3} svcs={4} coreMask=0x{5:X2}",
            BitConverter.ToUInt32(buf, 16), BitConverter.ToUInt32(buf, 20),
            BitConverter.ToUInt32(buf, 24), BitConverter.ToUInt32(buf, 28),
            BitConverter.ToUInt32(buf, 56), BitConverter.ToUInt32(buf, 60));
        Console.WriteLine("SERVERS   : rmtfs={0}/{1} (rd={2} wr={3}) tftp={4} servloc={5}",
            BitConverter.ToUInt32(buf, 32), BitConverter.ToUInt32(buf, 36),
            BitConverter.ToUInt32(buf, 40), BitConverter.ToUInt32(buf, 44),
            BitConverter.ToUInt32(buf, 48), BitConverter.ToUInt32(buf, 52));
        Console.WriteLine("DMS       : op_mode={0} rev='{1}'", BitConverter.ToUInt32(buf, 64), dmsRev);
        Console.WriteLine("UIM       : slots={0} active_slot={1} gw_pri=0x{2:X4} card={3} app_type={4} app_state={5}",
            BitConverter.ToUInt32(buf, 68), BitConverter.ToUInt32(buf, 76),
            BitConverter.ToUInt32(buf, 72), BitConverter.ToUInt32(buf, 80),
            BitConverter.ToUInt32(buf, 84), BitConverter.ToUInt32(buf, 88));
        Console.WriteLine("NAS       : reg={0} cs={1} ps={2} rat={3} plmn={4}/{5} home='{6}'",
            BitConverter.ToUInt32(buf, 92), BitConverter.ToUInt32(buf, 96),
            BitConverter.ToUInt32(buf, 100), BitConverter.ToUInt32(buf, 104),
            BitConverter.ToUInt32(buf, 108), BitConverter.ToUInt32(buf, 112), homeNet);
        Console.WriteLine("RF        : band={0} arfcn={1} rsrp={2} dBm rsrq={3} dB snr={4:F1} dB",
            BitConverter.ToUInt32(buf, 116), BitConverter.ToUInt32(buf, 120),
            BitConverter.ToInt32(buf, 124), BitConverter.ToInt32(buf, 128),
            BitConverter.ToInt32(buf, 132) / 10.0);
        if (ret >= 320u)
        {
            uint slotPresMask = BitConverter.ToUInt32(buf, 280);
            uint slotCarMask = BitConverter.ToUInt32(buf, 284);
            if ((slotCarMask & 0x3u) != 0u)
            {
                string s1 = Encoding.ASCII.GetString(buf, 288, 16).Split('\0')[0].Trim();
                string s2 = Encoding.ASCII.GetString(buf, 304, 16).Split('\0')[0].Trim();
                if (string.IsNullOrEmpty(s1)) s1 = ((slotPresMask & 1u) != 0u) ? "UNKNOWN" : "ABSENT";
                if (string.IsNullOrEmpty(s2)) s2 = ((slotPresMask & 2u) != 0u) ? "UNKNOWN" : "ABSENT";
                Console.WriteLine("SLOTS     : 1={0} 2={1}", s1, s2);
            }
        }
    }

    public static int Main(string[] args)
    {
        string cmd = args.Length > 0 ? args[0].ToLowerInvariant() : "status";
        if (cmd == "install-net")
        {
            string inf = args.Length >= 2 ? args[1] : @"C:\Users\Public\SocratesNet.inf";
            return CmdInstallNet(inf);
        }
        IntPtr h = OpenModem();
        try
        {
            if (cmd == "status")
            {
                CmdStatus(h);
            }
            else if (cmd == "op-mode" && args.Length >= 2)
            {
                uint mode = uint.Parse(args[1]);
                uint ret;
                bool ok = DeviceIoControl(h, IOCTL_SET_OP_MODE, BitConverter.GetBytes(mode), 4, null, 0, out ret, IntPtr.Zero);
                Console.WriteLine("SET_OP_MODE({0}) ok={1}", mode, ok);
            }
            else if (cmd == "qmi" && args.Length >= 3)
            {
                uint svc = uint.Parse(args[1]);
                ushort mid = Convert.ToUInt16(args[2], 16);
                byte[] tlvs = args.Length >= 4 ? ParseHex(args[3]) : new byte[0];
                uint st;
                byte[] rx = SendQmi(h, svc, mid, tlvs, 5000, out st);
                DumpQmiResp(string.Format("QMI(svc={0}, msg=0x{1:X4})", svc, mid), st, rx);
            }
            else if (cmd == "dpm-open")
            {
                // QMI_DPM_OPEN_PORT (svc=47, msg=0x0020)
                // TLV 0x11 Hardware Data Ports: count=1, ep_type=4(EMBEDDED), iface=1, rx_ep=2(AP_MODEM_TX), tx_ep=24(AP_MODEM_RX on SM8550 Kailua)
                uint epType = args.Length >= 2 ? uint.Parse(args[1]) : 4u;
                uint ifaceId = args.Length >= 3 ? uint.Parse(args[2]) : 1u;
                uint rxEp = args.Length >= 4 ? uint.Parse(args[3]) : 2u;
                uint txEp = args.Length >= 5 ? uint.Parse(args[4]) : 24u;
                byte[] hw = new byte[17];
                hw[0] = 1;
                BitConverter.GetBytes(epType).CopyTo(hw, 1);
                BitConverter.GetBytes(ifaceId).CopyTo(hw, 5);
                BitConverter.GetBytes(rxEp).CopyTo(hw, 9);
                BitConverter.GetBytes(txEp).CopyTo(hw, 13);
                var tlvs = new List<byte>();
                AddTlv(tlvs, 0x11, hw);
                uint st;
                byte[] rx = SendQmi(h, 47, 0x0020, tlvs.ToArray(), 5000, out st);
                DumpQmiResp(string.Format("DPM_OPEN_PORT(ep={0},if={1},rx={2},tx={3})", epType, ifaceId, rxEp, txEp), st, rx);
            }
            else if (cmd == "wds-bind")
            {
                uint epType = args.Length >= 2 ? uint.Parse(args[1]) : 4u;
                uint ifaceId = args.Length >= 3 ? uint.Parse(args[2]) : 1u;
                byte muxId = args.Length >= 4 ? byte.Parse(args[3]) : (byte)1;
                uint subId = args.Length >= 5 ? uint.Parse(args[4]) : 1u;
                uint st;
                // Bind mux data port FIRST (0x00A2), THEN bind subscription (0x00AF)
                var mux = new List<byte>();
                byte[] ep = new byte[8];
                BitConverter.GetBytes(epType).CopyTo(ep, 0);
                BitConverter.GetBytes(ifaceId).CopyTo(ep, 4);
                AddTlv(mux, 0x10, ep);
                AddTlv(mux, 0x11, new byte[] { muxId });
                DumpQmiResp(string.Format("WDS_BIND_MUX_DATA_PORT(ep={0},if={1},mux={2})", epType, ifaceId, muxId), 0, SendQmi(h, 1, 0x00A2, mux.ToArray(), 5000, out st));
                var sub = new List<byte>();
                AddTlv(sub, 0x01, BitConverter.GetBytes(subId));
                DumpQmiResp("WDS_BIND_SUBSCRIPTION(" + subId + ")", 0, SendQmi(h, 1, 0x00AF, sub.ToArray(), 5000, out st));
                // Set IP family IPv4
                var fam = new List<byte>();
                AddTlv(fam, 0x01, new byte[] { 0x04 });
                DumpQmiResp("WDS_SET_IP_FAMILY(IPv4)", 0, SendQmi(h, 1, 0x004D, fam.ToArray(), 5000, out st));
            }
            else if (cmd == "wds-start")
            {
                var tlvs = new List<byte>();
                string label;
                if (args.Length >= 3 && args[1] == "--profile")
                {
                    byte pidx = byte.Parse(args[2]);
                    AddTlv(tlvs, 0x31, new byte[] { pidx });
                    label = "profile=" + pidx;
                }
                else
                {
                    string apn = args.Length >= 2 ? args[1] : "3GNET";
                    AddTlv(tlvs, 0x14, Encoding.ASCII.GetBytes(apn));
                    AddTlv(tlvs, 0x19, new byte[] { 0x04 }); // IPv4
                    label = apn;
                }
                uint st;
                byte[] rx = SendQmi(h, 1, 0x0020, tlvs.ToArray(), 35000, out st);
                DumpQmiResp("WDS_START_NETWORK_INTERFACE(" + label + ")", st, rx);
                foreach (var t in DecodeTlvs(rx))
                {
                    if (t.Type == 0x01 && t.Value.Length >= 4)
                        Console.WriteLine("  pkt_data_handle=0x{0:X8}", BitConverter.ToUInt32(t.Value, 0));
                    else if (t.Type == 0x10 && t.Value.Length >= 2)
                        Console.WriteLine("  call_end_reason={0}", BitConverter.ToUInt16(t.Value, 0));
                    else if (t.Type == 0x11 && t.Value.Length >= 4)
                        Console.WriteLine("  verbose_call_end_reason: type={0} reason={1}",
                            BitConverter.ToUInt16(t.Value, 0), BitConverter.ToUInt16(t.Value, 2));
                }
            }
            else if (cmd == "wds-settings")
            {
                var tlvs = new List<byte>();
                AddTlv(tlvs, 0x10, BitConverter.GetBytes(0x00001F3Fu));
                uint st;
                byte[] rx = SendQmi(h, 1, 0x002D, tlvs.ToArray(), 5000, out st);
                DumpQmiResp("WDS_GET_CURRENT_SETTINGS", st, rx);
                foreach (var t in DecodeTlvs(rx))
                {
                    if ((t.Type == 0x15 || t.Type == 0x16 || t.Type == 0x1E || t.Type == 0x20 || t.Type == 0x21) && t.Value.Length == 4)
                    {
                        Console.WriteLine("  IPv4 TLV 0x{0:X2}: {1}.{2}.{3}.{4}",
                            t.Type, t.Value[3], t.Value[2], t.Value[1], t.Value[0]);
                    }
                }
            }
            else if (cmd == "ipa-init")
            {
                byte[] outBuf = new byte[80];
                uint ret;
                if (!DeviceIoControl(h, IOCTL_IPA_INIT, null, 0, outBuf, (uint)outBuf.Length, out ret, IntPtr.Zero))
                    throw new Exception("IOCTL_IPA_INIT failed: Win32=" + Marshal.GetLastWin32Error());
                Console.WriteLine("IPA_INIT  : ok={0} stepMask=0x{1:X4} fail={2}",
                    BitConverter.ToUInt32(outBuf, 0), BitConverter.ToUInt32(outBuf, 4), BitConverter.ToUInt32(outBuf, 60));
                Console.WriteLine("IP0       : addr=0x{0:X8} unit_khz={1} vote=0x{2:X8}",
                    BitConverter.ToUInt32(outBuf, 8), BitConverter.ToUInt32(outBuf, 12), BitConverter.ToUInt32(outBuf, 16));
                Console.WriteLine("SMMU      : cb={0} sGFSR=0x{1:X8}",
                    BitConverter.ToUInt32(outBuf, 20), BitConverter.ToUInt32(outBuf, 24));
                Console.WriteLine("IPA_HW    : flavor0=0x{0:X8} shmem=0x{1:X8}",
                    BitConverter.ToUInt32(outBuf, 28), BitConverter.ToUInt32(outBuf, 32));
                Console.WriteLine("GSI       : st_pre=0x{0:X8} st_post=0x{1:X8} hwp2=0x{2:X8} hwp4=0x{3:X8}",
                    BitConverter.ToUInt32(outBuf, 36), BitConverter.ToUInt32(outBuf, 40),
                    BitConverter.ToUInt32(outBuf, 44), BitConverter.ToUInt32(outBuf, 48));
                Console.WriteLine("PAS15     : r0=0x{0:X8} r1=0x{1:X8}",
                    BitConverter.ToUInt32(outBuf, 52), BitConverter.ToUInt32(outBuf, 56));
                Console.WriteLine("DATA      : tx={0} rx={1} lan_rx={2} drops={3}",
                    BitConverter.ToUInt32(outBuf, 64), BitConverter.ToUInt32(outBuf, 68),
                    BitConverter.ToUInt32(outBuf, 72), BitConverter.ToUInt32(outBuf, 76));
                if (BitConverter.ToUInt32(outBuf, 0) == 0) return 1;
            }
            else if (cmd == "ping5g" && args.Length >= 3)
            {
                // ping5g <src_ipv4> <dst_ipv4> [mux_id]
                var src = System.Net.IPAddress.Parse(args[1]).GetAddressBytes();
                var dst = System.Net.IPAddress.Parse(args[2]).GetAddressBytes();
                uint muxId = args.Length >= 4 ? uint.Parse(args[3]) : 1u;

                // Build 60-byte IPv4 + ICMP Echo Request (20B IP + 8B ICMP + 32B payload)
                byte[] ip = new byte[60];
                ip[0] = 0x45; ip[1] = 0x00; ip[2] = 0x00; ip[3] = 60;
                ip[4] = 0x12; ip[5] = 0x34; ip[6] = 0x00; ip[7] = 0x00;
                ip[8] = 64;   ip[9] = 1; // ICMP
                Array.Copy(src, 0, ip, 12, 4);
                Array.Copy(dst, 0, ip, 16, 4);
                uint s = 0;
                for (int i = 0; i < 20; i += 2) s += (uint)((ip[i] << 8) | ip[i + 1]);
                while ((s >> 16) != 0) s = (s & 0xFFFF) + (s >> 16);
                ushort ipcs = (ushort)~s;
                ip[10] = (byte)(ipcs >> 8); ip[11] = (byte)(ipcs & 0xFF);
                ip[20] = 8; ip[21] = 0; ip[24] = 0x55; ip[25] = 0xAA; ip[26] = 0x00; ip[27] = 0x01;
                for (int i = 28; i < 60; i++) ip[i] = (byte)('a' + (i - 28) % 23);
                s = 0;
                for (int i = 20; i < 60; i += 2) s += (uint)((ip[i] << 8) | ip[i + 1]);
                while ((s >> 16) != 0) s = (s & 0xFFFF) + (s >> 16);
                ushort iccs = (ushort)~s;
                ip[22] = (byte)(iccs >> 8); ip[23] = (byte)(iccs & 0xFF);

                byte[] txBuf = new byte[12 + 2048];
                BitConverter.GetBytes(muxId).CopyTo(txBuf, 0);
                BitConverter.GetBytes((uint)ip.Length).CopyTo(txBuf, 4);
                Array.Copy(ip, 0, txBuf, 12, ip.Length);
                byte[] txOut = new byte[txBuf.Length];
                uint ret;
                if (!DeviceIoControl(h, IOCTL_DATA_TX, txBuf, (uint)txBuf.Length, txOut, (uint)txOut.Length, out ret, IntPtr.Zero))
                    throw new Exception("IOCTL_DATA_TX failed: Win32=" + Marshal.GetLastWin32Error());
                Console.WriteLine("TX ICMP60 {0} -> {1} mux={2} status={3}", args[1], args[2], muxId, BitConverter.ToUInt32(txOut, 8));

                var sw = System.Diagnostics.Stopwatch.StartNew();
                byte[] rxOut = new byte[12 + 2048];
                while (sw.ElapsedMilliseconds < 3000)
                {
                    if (!DeviceIoControl(h, IOCTL_DATA_RX, null, 0, rxOut, (uint)rxOut.Length, out ret, IntPtr.Zero))
                        throw new Exception("IOCTL_DATA_RX failed: Win32=" + Marshal.GetLastWin32Error());
                    uint rst = BitConverter.ToUInt32(rxOut, 8);
                    uint rlen = BitConverter.ToUInt32(rxOut, 4);
                    if (rst == 0 && rlen > 0)
                    {
                        byte[] pkt = new byte[rlen];
                        Array.Copy(rxOut, 12, pkt, 0, (int)rlen);
                        int ver = (pkt[0] >> 4);
                        if (ver == 4 && rlen >= 20)
                        {
                            Console.WriteLine("RX IPv4 ({0} ms) mux={1} len={2} proto={3} {4}.{5}.{6}.{7} -> {8}.{9}.{10}.{11} icmpType={12}",
                                sw.ElapsedMilliseconds, BitConverter.ToUInt32(rxOut, 0), rlen, pkt[9],
                                pkt[12], pkt[13], pkt[14], pkt[15], pkt[16], pkt[17], pkt[18], pkt[19],
                                (rlen > 20 ? pkt[20].ToString() : "?"));
                            if (pkt[9] == 1 && rlen >= 28 && pkt[20] == 0)
                            {
                                Console.WriteLine("5G NR SA ICMP ECHO REPLY RECEIVED IN {0} ms!!", sw.ElapsedMilliseconds);
                                break;
                            }
                        }
                        else
                        {
                            Console.WriteLine("RX pkt ({0} ms) mux={1} len={2} hdr={3}", sw.ElapsedMilliseconds, BitConverter.ToUInt32(rxOut, 0), rlen, HexStr(pkt));
                        }
                    }
                    else
                    {
                        System.Threading.Thread.Sleep(20);
                    }
                }
            }
            else if (cmd == "dns5g" && args.Length >= 3)
            {
                // dns5g <src_ipv4> <dns_ipv4> [mux_id]  -> UDP/53 query for www.baidu.com A
                var src = System.Net.IPAddress.Parse(args[1]).GetAddressBytes();
                var dst = System.Net.IPAddress.Parse(args[2]).GetAddressBytes();
                uint muxId = args.Length >= 4 ? uint.Parse(args[3]) : 1u;
                byte[] dns = new byte[] {
                    0xAB, 0xCD, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                    3, (byte)'w', (byte)'w', (byte)'w', 5, (byte)'b', (byte)'a', (byte)'i', (byte)'d', (byte)'u', 3, (byte)'c', (byte)'o', (byte)'m', 0,
                    0x00, 0x01, 0x00, 0x01
                };
                int udpLen = 8 + dns.Length;
                int totLen = 20 + udpLen;
                byte[] ip = new byte[totLen];
                ip[0] = 0x45; ip[1] = 0x00; ip[2] = (byte)(totLen >> 8); ip[3] = (byte)(totLen & 0xFF);
                ip[4] = 0x56; ip[5] = 0x78; ip[8] = 64; ip[9] = 17; // UDP
                Array.Copy(src, 0, ip, 12, 4);
                Array.Copy(dst, 0, ip, 16, 4);
                uint s = 0;
                for (int i = 0; i < 20; i += 2) s += (uint)((ip[i] << 8) | ip[i + 1]);
                while ((s >> 16) != 0) s = (s & 0xFFFF) + (s >> 16);
                ushort ipcs = (ushort)~s;
                ip[10] = (byte)(ipcs >> 8); ip[11] = (byte)(ipcs & 0xFF);
                // UDP header: sport=53123, dport=53, len=udpLen + RFC768 checksum
                ip[20] = (byte)(53123 >> 8); ip[21] = (byte)(53123 & 0xFF);
                ip[22] = 0; ip[23] = 53;
                ip[24] = (byte)(udpLen >> 8); ip[25] = (byte)(udpLen & 0xFF);
                Array.Copy(dns, 0, ip, 28, dns.Length);
                uint us = 0;
                for (int i = 12; i < 20; i += 2) us += (uint)((ip[i] << 8) | ip[i + 1]);
                us += 17u + (uint)udpLen;
                for (int i = 20; i < totLen; i += 2)
                    us += (uint)((ip[i] << 8) | (i + 1 < totLen ? ip[i + 1] : 0));
                while ((us >> 16) != 0) us = (us & 0xFFFF) + (us >> 16);
                ushort ucs = (ushort)~us;
                if (ucs == 0) ucs = 0xFFFF;
                ip[26] = (byte)(ucs >> 8); ip[27] = (byte)(ucs & 0xFF);

                byte[] txBuf = new byte[12 + 2048];
                BitConverter.GetBytes(muxId).CopyTo(txBuf, 0);
                BitConverter.GetBytes((uint)ip.Length).CopyTo(txBuf, 4);
                Array.Copy(ip, 0, txBuf, 12, ip.Length);
                byte[] txOut = new byte[txBuf.Length];
                uint ret;
                DeviceIoControl(h, IOCTL_DATA_TX, txBuf, (uint)txBuf.Length, txOut, (uint)txOut.Length, out ret, IntPtr.Zero);
                Console.WriteLine("TX DNS {0} -> {1}:53 len={2} status={3}", args[1], args[2], ip.Length, BitConverter.ToUInt32(txOut, 8));

                var sw = System.Diagnostics.Stopwatch.StartNew();
                byte[] rxOut = new byte[12 + 2048];
                while (sw.ElapsedMilliseconds < 3000)
                {
                    DeviceIoControl(h, IOCTL_DATA_RX, null, 0, rxOut, (uint)rxOut.Length, out ret, IntPtr.Zero);
                    uint rst = BitConverter.ToUInt32(rxOut, 8);
                    uint rlen = BitConverter.ToUInt32(rxOut, 4);
                    if (rst == 0 && rlen > 0)
                    {
                        byte[] pkt = new byte[rlen];
                        Array.Copy(rxOut, 12, pkt, 0, (int)rlen);
                        Console.WriteLine("RX DNS ({0} ms) mux={1} len={2} proto={3} {4}.{5}.{6}.{7} -> {8}.{9}.{10}.{11}",
                            sw.ElapsedMilliseconds, BitConverter.ToUInt32(rxOut, 0), rlen, (rlen > 9 ? pkt[9] : 0),
                            pkt[12], pkt[13], pkt[14], pkt[15], pkt[16], pkt[17], pkt[18], pkt[19]);
                        Console.WriteLine("  RAW: {0}", HexStr(pkt));
                        break;
                    }
                    System.Threading.Thread.Sleep(20);
                }
            }
            else if (cmd == "wda-fmt")
            {
                // QMI_WDA_SET_DATA_FORMAT (svc=26, msg=0x0020)
                // TLV 0x11 link_layer_protocol = 2 (Raw IP)
                // TLV 0x12 ul_data_aggregation_protocol = 9 (QMAPv5)
                // TLV 0x13 dl_data_aggregation_protocol = 9 (QMAPv5)
                // TLV 0x15 dl_data_aggregation_max_datagrams = 32
                // TLV 0x16 dl_data_aggregation_max_size = 16384
                // TLV 0x17 ep_id: ep_type=5 (BAM_DMUX? no, EMBEDDED=2, HSIC=1, PCIE=3, BAM=5), iface_id=1
                var tlvs = new List<byte>();
                AddTlv(tlvs, 0x11, BitConverter.GetBytes(2u));
                AddTlv(tlvs, 0x12, BitConverter.GetBytes(9u));
                AddTlv(tlvs, 0x13, BitConverter.GetBytes(9u));
                AddTlv(tlvs, 0x15, BitConverter.GetBytes(32u));
                AddTlv(tlvs, 0x16, BitConverter.GetBytes(32768u));
                uint epType = args.Length >= 2 ? uint.Parse(args[1]) : 5u;
                uint ifaceId = args.Length >= 3 ? uint.Parse(args[2]) : 1u;
                byte[] ep = new byte[8];
                BitConverter.GetBytes(epType).CopyTo(ep, 0);
                BitConverter.GetBytes(ifaceId).CopyTo(ep, 4);
                AddTlv(tlvs, 0x17, ep);
                uint st;
                byte[] rx = SendQmi(h, 26, 0x0020, tlvs.ToArray(), 5000, out st);
                DumpQmiResp(string.Format("WDA_SET_DATA_FORMAT(ep={0},if={1})", epType, ifaceId), st, rx);
            }
            else if (cmd == "connect")
            {
                byte profile = 1;
                uint gwMetric = 50;
                for (int i = 1; i < args.Length; i++)
                {
                    if (args[i] == "--default") gwMetric = 10;
                    else byte.TryParse(args[i], out profile);
                }

                // 0. Check active SIM slot for DSDS subscription index (slot 2 -> sub 1, slot 1 -> sub 0)
                byte[] sbuf = new byte[512];
                uint ret;
                if (!DeviceIoControl(h, IOCTL_GET_STATUS, null, 0, sbuf, (uint)sbuf.Length, out ret, IntPtr.Zero))
                    throw new Exception("IOCTL_GET_STATUS failed");
                uint activeSlot = BitConverter.ToUInt32(sbuf, 76);
                uint subId = (activeSlot == 2u) ? 1u : 0u;
                Console.WriteLine("[1/6] Modem active_slot={0} -> subId={1}, profile={2}", activeSlot, subId, profile);

                // 1. IPA init
                byte[] ipaOut = new byte[80];
                if (!DeviceIoControl(h, IOCTL_IPA_INIT, null, 0, ipaOut, (uint)ipaOut.Length, out ret, IntPtr.Zero))
                    throw new Exception("IOCTL_IPA_INIT failed");
                uint ipaOk = BitConverter.ToUInt32(ipaOut, 0);
                uint stepMask = BitConverter.ToUInt32(ipaOut, 4);
                Console.WriteLine("[2/6] IPA_INIT ok={0} stepMask=0x{1:X4}", ipaOk, stepMask);
                if (ipaOk == 0) return 1;

                // 2. DPM_OPEN_PORT (ep=4 EMBEDDED, if=1, rx=2, tx=24)
                uint st;
                byte[] hw = new byte[17];
                hw[0] = 1;
                BitConverter.GetBytes(4u).CopyTo(hw, 1);
                BitConverter.GetBytes(1u).CopyTo(hw, 5);
                BitConverter.GetBytes(2u).CopyTo(hw, 9);
                BitConverter.GetBytes(24u).CopyTo(hw, 13);
                var tlvs = new List<byte>();
                AddTlv(tlvs, 0x11, hw);
                byte[] rx = SendQmi(h, 47, 0x0020, tlvs.ToArray(), 5000, out st);
                DumpQmiResp("[3/6] DPM_OPEN_PORT(4,1,2,24)", st, rx);

                // 3. WDA_SET_DATA_FORMAT (Raw-IP, UL/DL QMAPv5)
                tlvs.Clear();
                AddTlv(tlvs, 0x11, BitConverter.GetBytes(2u));
                AddTlv(tlvs, 0x12, BitConverter.GetBytes(9u));
                AddTlv(tlvs, 0x13, BitConverter.GetBytes(9u));
                AddTlv(tlvs, 0x15, BitConverter.GetBytes(32u));
                AddTlv(tlvs, 0x16, BitConverter.GetBytes(32768u));
                byte[] ep = new byte[8];
                BitConverter.GetBytes(4u).CopyTo(ep, 0);
                BitConverter.GetBytes(1u).CopyTo(ep, 4);
                AddTlv(tlvs, 0x17, ep);
                rx = SendQmi(h, 26, 0x0020, tlvs.ToArray(), 5000, out st);
                DumpQmiResp("[4/6] WDA_SET_DATA_FORMAT", st, rx);

                // 4. WDS bind mux -> bind sub -> IPv4 -> start
                tlvs.Clear();
                AddTlv(tlvs, 0x10, ep);
                AddTlv(tlvs, 0x11, new byte[] { 1 });
                SendQmi(h, 1, 0x00A2, tlvs.ToArray(), 5000, out st);

                tlvs.Clear();
                AddTlv(tlvs, 0x01, BitConverter.GetBytes(subId));
                SendQmi(h, 1, 0x00AF, tlvs.ToArray(), 5000, out st);

                tlvs.Clear();
                AddTlv(tlvs, 0x01, new byte[] { 0x04 });
                SendQmi(h, 1, 0x004D, tlvs.ToArray(), 5000, out st);

                tlvs.Clear();
                AddTlv(tlvs, 0x31, new byte[] { profile });
                rx = SendQmi(h, 1, 0x0020, tlvs.ToArray(), 35000, out st);
                DumpQmiResp("[5/6] WDS_START_NETWORK_INTERFACE", st, rx);

                // 5. WDS_GET_CURRENT_SETTINGS
                tlvs.Clear();
                AddTlv(tlvs, 0x10, BitConverter.GetBytes(0x00001F3Fu));
                rx = SendQmi(h, 1, 0x002D, tlvs.ToArray(), 5000, out st);
                string myIp = null, gwIp = null, maskIp = null, dns1 = null, dns2 = null;
                foreach (var t in DecodeTlvs(rx))
                {
                    if (t.Value.Length == 4)
                    {
                        string ipStr = string.Format("{0}.{1}.{2}.{3}", t.Value[3], t.Value[2], t.Value[1], t.Value[0]);
                        if (t.Type == 0x1E) myIp = ipStr;
                        else if (t.Type == 0x20) gwIp = ipStr;
                        else if (t.Type == 0x21) maskIp = ipStr;
                        else if (t.Type == 0x15) dns1 = ipStr;
                        else if (t.Type == 0x16) dns2 = ipStr;
                    }
                }
                Console.WriteLine("[6/6] 5G IPv4={0} mask={1} gw={2} dns1={3} dns2={4}", myIp, maskIp, gwIp, dns1, dns2);
                if (string.IsNullOrEmpty(myIp) || string.IsNullOrEmpty(gwIp) || string.IsNullOrEmpty(maskIp))
                {
                    Console.WriteLine("ERROR: Missing IPv4 settings from WDS");
                    return 1;
                }

                string ifName = FindSocratesAdapterName();
                if (string.IsNullOrEmpty(ifName))
                {
                    Console.WriteLine("WARN: Socrates 5G Cellular NDIS adapter not found (run install-net first)");
                    return 0;
                }
                Console.WriteLine("Configuring Windows adapter \"{0}\" (gwmetric={1}, mtu=1432)...", ifName, gwMetric);
                Console.WriteLine("  set address: " + RunNetsh(string.Format("interface ipv4 set address name=\"{0}\" source=static address={1} mask={2} gateway={3} gwmetric={4}", ifName, myIp, maskIp, gwIp, gwMetric)));
                if (!string.IsNullOrEmpty(dns1))
                    Console.WriteLine("  set dns1   : " + RunNetsh(string.Format("interface ipv4 set dnsservers name=\"{0}\" source=static address={1} register=none validate=no", ifName, dns1)));
                if (!string.IsNullOrEmpty(dns2))
                    Console.WriteLine("  add dns2   : " + RunNetsh(string.Format("interface ipv4 add dnsservers name=\"{0}\" address={1} index=2 validate=no", ifName, dns2)));
                Console.WriteLine("  set mtu    : " + RunNetsh(string.Format("interface ipv4 set subinterface \"{0}\" mtu=1432 store=active", ifName)));
                Console.WriteLine("5G CELLULAR ADAPTER READY!");
            }
            else
            {
                Console.WriteLine("Usage: socrates_modem_ctl.exe [status | install-net [inf] | connect [profile] [--default] | ipa-init | dpm-open | wda-fmt | wds-bind | wds-start | wds-settings | ping5g | dns5g | qmi]");
                return 2;
            }
            return 0;
        }
        finally
        {
            CloseHandle(h);
        }
    }
}
