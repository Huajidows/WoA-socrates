#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Prepare offline WinRM remote management (and optional local admin Unattend.xml)
on a mounted Windows 11 ARM64 volume (e.g. W:\\) BEFORE streaming the 4Kn VHDX
to Redmi K60 Pro (socrates).

Two supported modes:
  1. WinRM-only mode (default, no --username):
     Leaves Windows OOBE intact so you create your local account interactively,
     while staging Windows\\Setup\\Scripts\\SetupComplete.cmd to enable local-subnet
     WinRM (TCP 5985) automatically once Setup finishes.

  2. Optional pre-created local Administrator + skip forced-online OOBE mode
     (--username <USER> --password <PASS>, or --prompt-password):
     Generates an official Microsoft ARM64 Windows\\Panther\\Unattend.xml that:
       - creates your custom local Administrator account (NO default passwords!);
       - skips forced online/MSA screens in OOBE (does NOT bypass Windows activation;
         activate Windows normally with your own genuine license once online);
       - optionally imports a temporary PC hotspot Wi-Fi profile (--wifi-ssid / --wifi-password);
       - enables local-subnet WinRM (TCP 5985) on first logon;
       - optionally runs `diskpart` `extend filesystem` and `Install-SocratesDrivers.ps1`;
       - AUTOMATICALLY DELETES Unattend.xml and the temporary Wi-Fi XML right after
         first logon so zero plaintext passwords remain on disk!

Examples:
  # Mode 1: Only pre-enable WinRM (manual OOBE)
  python tools\\Prepare-OfflineWinRM.py --win-root W:\\

  # Mode 2: Pre-create local admin + skip OOBE + auto-connect PC hotspot + enable WinRM
  python tools\\Prepare-OfflineWinRM.py --win-root W:\\ \\
      --username <YOUR_USERNAME> --password <YOUR_PASSWORD> \\
      --wifi-ssid <HOTSPOT_SSID> --wifi-password <HOTSPOT_PASSWORD>
"""
from __future__ import annotations

import argparse
import getpass
import pathlib
import shutil
from xml.sax.saxutils import escape as xml_escape


def build_wlan_profile_xml(ssid: str, password: str) -> str:
    ssid_xml = xml_escape(ssid)
    pass_xml = xml_escape(password)
    ssid_hex = ssid.encode("utf-8").hex().upper()
    return f"""<?xml version="1.0"?>
<WLANProfile xmlns="http://www.microsoft.com/networking/WLAN/profile/v1">
  <name>{ssid_xml}</name>
  <SSIDConfig>
    <SSID>
      <hex>{ssid_hex}</hex>
      <name>{ssid_xml}</name>
    </SSID>
  </SSIDConfig>
  <connectionType>ESS</connectionType>
  <connectionMode>auto</connectionMode>
  <MSM>
    <security>
      <authEncryption>
        <authentication>WPA2PSK</authentication>
        <encryption>AES</encryption>
        <useOneX>false</useOneX>
      </authEncryption>
      <sharedKey>
        <keyType>passPhrase</keyType>
        <protected>false</protected>
        <keyMaterial>{pass_xml}</keyMaterial>
      </sharedKey>
    </security>
  </MSM>
</WLANProfile>
"""


def build_unattend_xml(
    username: str,
    password: str,
    wifi_ssid: str | None,
    auto_extend: bool,
    auto_install_drivers: bool,
) -> str:
    u_xml = xml_escape(username)
    p_xml = xml_escape(password)

    cmds: list[tuple[str, str]] = []
    if wifi_ssid:
        ssid_cmd = wifi_ssid.replace('"', "")
        cmds.append(
            (
                "Import and connect temporary Wi-Fi profile",
                f'cmd /c "netsh wlan add profile filename=C:\\Windows\\Temp\\woa_wlan.xml user=all && netsh wlan connect name=\\"{ssid_cmd}\\""',
            )
        )

    cmds.append(
        (
            "Enable local-subnet WinRM (TCP 5985)",
            'powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\\WoA-socrates\\tools\\Enable-WinRM.ps1',
        )
    )

    if auto_extend:
        cmds.append(
            (
                "Extend C: NTFS filesystem to full win11 partition",
                'cmd /c "(echo select volume C & echo extend filesystem & echo exit) | diskpart"',
            )
        )

    if auto_install_drivers:
        cmds.append(
            (
                "Run Install-SocratesDrivers.ps1",
                'powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\\WoA-socrates\\Install-SocratesDrivers.ps1',
            )
        )

    # Always clean up Unattend.xml and temporary Wi-Fi XML so plaintext passwords never remain on disk
    cmds.append(
        (
            "Clean up Unattend.xml and temporary Wi-Fi credentials",
            'cmd /c "del /f /q C:\\Windows\\Panther\\Unattend.xml C:\\Windows\\Panther\\Unattend\\Unattend.xml C:\\Windows\\Temp\\woa_wlan.xml 2>nul"',
        )
    )

    flc_blocks = []
    for order, (desc, cmdline) in enumerate(cmds, start=1):
        flc_blocks.append(
            f"""        <SynchronousCommand wcm:action="add">
          <Order>{order}</Order>
          <Description>{xml_escape(desc)}</Description>
          <CommandLine>{xml_escape(cmdline)}</CommandLine>
          <RequiresUserInput>false</RequiresUserInput>
        </SynchronousCommand>"""
        )
    flc_xml = "\n".join(flc_blocks)

    return f"""<?xml version="1.0" encoding="utf-8"?>
<unattend xmlns="urn:schemas-microsoft-com:unattend"
          xmlns:wcm="http://schemas.microsoft.com/WMIConfig/2002/State">
  <settings pass="oobeSystem">
    <component name="Microsoft-Windows-Shell-Setup"
               processorArchitecture="arm64"
               publicKeyToken="31bf3856ad364e35"
               language="neutral"
               versionScope="nonSxS">
      <OOBE>
        <HideEULAPage>true</HideEULAPage>
        <HideOEMRegistrationScreen>true</HideOEMRegistrationScreen>
        <HideOnlineAccountScreens>true</HideOnlineAccountScreens>
        <HideWirelessSetupInOOBE>true</HideWirelessSetupInOOBE>
        <ProtectYourPC>3</ProtectYourPC>
      </OOBE>
      <UserAccounts>
        <LocalAccounts>
          <LocalAccount wcm:action="add">
            <Name>{u_xml}</Name>
            <DisplayName>{u_xml}</DisplayName>
            <Group>Administrators</Group>
            <Password>
              <Value>{p_xml}</Value>
              <PlainText>true</PlainText>
            </Password>
          </LocalAccount>
        </LocalAccounts>
      </UserAccounts>
      <AutoLogon>
        <Enabled>true</Enabled>
        <LogonCount>1</LogonCount>
        <Username>{u_xml}</Username>
        <Password>
          <Value>{p_xml}</Value>
          <PlainText>true</PlainText>
        </Password>
      </AutoLogon>
      <FirstLogonCommands>
{flc_xml}
      </FirstLogonCommands>
    </component>
  </settings>
</unattend>
"""


def build_setup_complete_cmd(has_wlan: bool, wifi_ssid: str | None) -> str:
    lines = [
        "@echo off",
        "rem Pre-staged by WoA-socrates tools\\Prepare-OfflineWinRM.py",
    ]
    if has_wlan and wifi_ssid:
        ssid_clean = wifi_ssid.replace('"', "")
        lines.append(
            f'if exist C:\\Windows\\Temp\\woa_wlan.xml (netsh wlan add profile filename=C:\\Windows\\Temp\\woa_wlan.xml user=all && netsh wlan connect name="{ssid_clean}" && del /f /q C:\\Windows\\Temp\\woa_wlan.xml)'
        )
    lines.append(
        "if exist C:\\WoA-socrates\\tools\\Enable-WinRM.ps1 (powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\\WoA-socrates\\tools\\Enable-WinRM.ps1 > C:\\Users\\Public\\woa_winrm_setup.log 2>&1)"
    )
    return "\r\n".join(lines) + "\r\n"


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Stage offline local-subnet WinRM (and optional local admin Unattend.xml) on W:\\ before streaming.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    ap.add_argument("--win-root", required=True, help="Offline mounted Windows drive/directory (e.g. W:\\)")
    ap.add_argument("--username", default=None, help="Optional: local Administrator username to pre-create (skips forced-online OOBE)")
    ap.add_argument("--password", default=None, help="Password for --username (never hardcoded; required if --username is set unless --prompt-password)")
    ap.add_argument("--prompt-password", action="store_true", help="Prompt interactively for --username password instead of passing on CLI")
    ap.add_argument("--wifi-ssid", default=None, help="Optional: temporary Wi-Fi / PC hotspot SSID to auto-connect on first boot")
    ap.add_argument("--wifi-password", default=None, help="Optional: WPA2 password for --wifi-ssid")
    ap.add_argument("--auto-extend", action="store_true", help="In Unattend mode, automatically run diskpart 'extend filesystem' on C:")
    ap.add_argument("--auto-install-drivers", action="store_true", help="In Unattend mode, automatically run C:\\WoA-socrates\\Install-SocratesDrivers.ps1")
    args = ap.parse_args()

    win_root = pathlib.Path(args.win_root)
    win_dir = win_root / "Windows"
    if not win_dir.is_dir():
        raise SystemExit(f"[ERROR] {win_dir} not found. Pass the root of the mounted offline Windows image (e.g. --win-root W:\\).")

    if args.wifi_ssid and not args.wifi_password:
        ap.error("--wifi-password is required when --wifi-ssid is specified.")
    if args.wifi_password and not args.wifi_ssid:
        ap.error("--wifi-ssid is required when --wifi-password is specified.")

    password = args.password
    if args.username:
        if args.prompt_password and not password:
            password = getpass.getpass(f"Enter password for local admin '{args.username}': ")
        if not password:
            ap.error("When --username is specified, you MUST provide --password <PASS> or --prompt-password (no default password is allowed).")

    # Copy Enable-WinRM.ps1 and Disable-WinRM.ps1 into W:\WoA-socrates\tools\
    here = pathlib.Path(__file__).resolve().parent
    dst_tools = win_root / "WoA-socrates" / "tools"
    dst_tools.mkdir(parents=True, exist_ok=True)
    for helper in ("Enable-WinRM.ps1", "Disable-WinRM.ps1"):
        src_h = here / helper
        if src_h.is_file():
            shutil.copy2(src_h, dst_tools / helper)
            print(f"[OK] Staged {dst_tools / helper}")

    # Optional temporary Wi-Fi profile XML
    if args.wifi_ssid and args.wifi_password:
        temp_dir = win_dir / "Temp"
        temp_dir.mkdir(parents=True, exist_ok=True)
        wlan_path = temp_dir / "woa_wlan.xml"
        wlan_path.write_text(build_wlan_profile_xml(args.wifi_ssid, args.wifi_password), encoding="utf-8")
        print(f"[OK] Staged temporary Wi-Fi profile -> {wlan_path} (will auto-delete on first boot)")

    if args.username:
        panther_dir = win_dir / "Panther"
        panther_dir.mkdir(parents=True, exist_ok=True)
        unattend_path = panther_dir / "Unattend.xml"
        xml_text = build_unattend_xml(
            username=args.username,
            password=password,
            wifi_ssid=args.wifi_ssid,
            auto_extend=args.auto_extend,
            auto_install_drivers=args.auto_install_drivers,
        )
        unattend_path.write_text(xml_text, encoding="utf-8")
        print(f"[OK] Generated ARM64 Unattend.xml -> {unattend_path}")
        print(f"     - Pre-created local Administrator: {args.username} (OOBE online screen skipped; activation untouched)")
        print("     - FirstLogonCommands will enable LocalSubnet WinRM (TCP 5985) and delete Unattend.xml / woa_wlan.xml.")
    else:
        scripts_dir = win_dir / "Setup" / "Scripts"
        scripts_dir.mkdir(parents=True, exist_ok=True)
        sc_path = scripts_dir / "SetupComplete.cmd"
        sc_path.write_bytes(build_setup_complete_cmd(bool(args.wifi_ssid), args.wifi_ssid).encode("ascii"))
        print(f"[OK] Staged WinRM-only SetupComplete.cmd -> {sc_path}")
        print("     - OOBE remains interactive (you will create your local account during OOBE).")
        print("     - SetupComplete.cmd will enable LocalSubnet WinRM (TCP 5985) automatically.")

    print("\n[SECURITY REMINDER] After completing remote setup & verification, change your password as needed")
    print("                    or run C:\\WoA-socrates\\tools\\Disable-WinRM.ps1 to disable WinRM.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
