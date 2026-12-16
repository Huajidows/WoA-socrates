#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate and Authenticode-sign a dual-hash (SHA-1 + SHA-256) Windows Catalog (.cat).

Matches the exact Microsoft Catalog v2 layout verified on Windows 11 ARM64 (24H2/25H2):
  - Both SHA-1 (3-attr) and SHA-256 (4-attr with SPC_INDIRECT_DATA) CTL entries per file,
    sorted ascending by raw SubjectIdentifier for CertFindSubjectInCTL binary search.
  - PE Authenticode digest for .sys/.dll/.exe and flat digest for .inf.
  - Current UTC effectiveDate and SPC_SP_OPUS_INFO_OBJID in PKCS#7 v1.5 SignerInfo.
"""

from __future__ import annotations

import datetime
import hashlib
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Iterable


def der_len(n: int) -> bytes:
    if n < 0x80:
        return bytes([n])
    b = n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([0x80 | len(b)]) + b


def der_tlv(tag: int, val: bytes) -> bytes:
    return bytes([tag]) + der_len(len(val)) + val


def der_seq(items: Iterable[bytes]) -> bytes:
    return der_tlv(0x30, b"".join(items))


def der_set(items: Iterable[bytes]) -> bytes:
    return der_tlv(0x31, b"".join(sorted(items)))


def der_int(v: int) -> bytes:
    if v == 0:
        return der_tlv(0x02, b"\x00")
    b = v.to_bytes((v.bit_length() + 8) // 8, "big", signed=True)
    return der_tlv(0x02, b)


def der_oct(b: bytes) -> bytes:
    return der_tlv(0x04, b)


def der_null() -> bytes:
    return b"\x05\x00"


def der_oid(oid: str) -> bytes:
    parts = [int(x) for x in oid.split(".")]
    out = bytearray([40 * parts[0] + parts[1]])
    for p in parts[2:]:
        if p == 0:
            out.append(0)
        else:
            enc = []
            while p:
                enc.append(p & 0x7F)
                p >>= 7
            enc.reverse()
            for i in range(len(enc) - 1):
                out.append(enc[i] | 0x80)
            out.append(enc[-1])
    return der_tlv(0x06, bytes(out))


def der_bmp(s: str) -> bytes:
    return der_tlv(0x1E, s.encode("utf-16-be"))


def der_utctime(s: str) -> bytes:
    return der_tlv(0x17, s.encode("ascii"))


def der_ctx(num: int, val: bytes, constructed: bool = True) -> bytes:
    return der_tlv((0xA0 if constructed else 0x80) | num, val)


def pe_authenticode_digest(path: Path, algo: str) -> bytes:
    data = path.read_bytes()
    h = hashlib.new(algo)
    if len(data) < 0x40 or data[:2] != b"MZ":
        h.update(data)
        return h.digest()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\x00\x00":
        h.update(data)
        return h.digest()
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    checksum_off = opt + 64
    if magic == 0x20B:
        dd_off = opt + 112
    elif magic == 0x10B:
        dd_off = opt + 96
    else:
        h.update(data)
        return h.digest()
    cert_dd_off = dd_off + 4 * 8
    cert_off, cert_sz = struct.unpack_from("<II", data, cert_dd_off)
    num_sec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe + 20)[0]
    size_of_headers = struct.unpack_from("<I", data, opt + 60)[0]

    h.update(data[:checksum_off])
    h.update(data[checksum_off + 4:cert_dd_off])
    h.update(data[cert_dd_off + 8:size_of_headers])

    sec_table = opt + opt_sz
    sections = []
    for i in range(num_sec):
        s_off = sec_table + i * 40
        raw_sz, raw_ptr = struct.unpack_from("<II", data, s_off + 16)
        if raw_sz > 0:
            sections.append((raw_ptr, raw_sz))
    sections.sort(key=lambda x: x[0])
    sum_hashed = size_of_headers
    for raw_ptr, raw_sz in sections:
        h.update(data[raw_ptr:raw_ptr + raw_sz])
        sum_hashed = max(sum_hashed, raw_ptr + raw_sz)

    end_excl_cert = (
        len(data) - cert_sz
        if (cert_off > 0 and cert_sz > 0 and cert_off + cert_sz == len(data))
        else len(data)
    )
    if end_excl_cert > sum_hashed:
        h.update(data[sum_hashed:end_excl_cert])
    return h.digest()


def utf16le_nul(s: str) -> bytes:
    return (s + "\x00").encode("utf-16-le")


OID_SHA256 = "2.16.840.1.101.3.4.2.1"
OID_CTL = "1.3.6.1.4.1.311.10.1"
OID_CATALOG_LIST = "1.3.6.1.4.1.311.12.1.1"
OID_CATALOG_LIST_MEMBER_V2 = "1.3.6.1.4.1.311.12.1.3"
OID_CAT_NAMEVALUE = "1.3.6.1.4.1.311.12.2.1"
OID_CAT_MEMBERINFO2 = "1.3.6.1.4.1.311.12.2.3"
OID_SPC_INDIRECT_DATA = "1.3.6.1.4.1.311.2.1.4"
OID_SPC_PE_IMAGE_DATA = "1.3.6.1.4.1.311.2.1.15"
OID_SPC_LINK_OBSOLETE = "1.3.6.1.4.1.311.2.1.25"


def make_namevalue_attr(name: str, flags: int, value: bytes) -> bytes:
    nv = der_seq([der_bmp(name), der_int(flags), der_oct(value)])
    return der_seq([der_oid(OID_CAT_NAMEVALUE), der_set([nv])])


def make_namevalue_ext(name: str, flags: int, value: bytes) -> bytes:
    nv = der_seq([der_bmp(name), der_int(flags), der_oct(value)])
    return der_seq([der_oid(OID_CAT_NAMEVALUE), der_oct(nv)])


def make_memberinfo2_attr(is_pe: bool) -> bytes:
    tag = 0x80 if is_pe else 0x82
    return der_seq([der_oid(OID_CAT_MEMBERINFO2), der_set([bytes([tag, 0x00])])])


def make_spc_indirect_data_attr(is_pe: bool, digest: bytes) -> bytes:
    empty_link = der_ctx(2, der_ctx(0, b"", constructed=False), constructed=True)
    if is_pe:
        pe_data = der_seq([der_tlv(0x03, b"\x05\xA0"), der_ctx(0, empty_link, constructed=True)])
        data_attr = der_seq([der_oid(OID_SPC_PE_IMAGE_DATA), pe_data])
    else:
        data_attr = der_seq([der_oid(OID_SPC_LINK_OBSOLETE), empty_link])
    alg_id = der_seq([der_oid(OID_SHA256), der_null()])
    digest_info = der_seq([alg_id, der_oct(digest)])
    indirect = der_seq([data_attr, digest_info])
    return der_seq([der_oid(OID_SPC_INDIRECT_DATA), der_set([indirect])])


def build_ctl(pkg_dir: Path, files: list[Path], hwids: list[str]) -> bytes:
    entry_pairs: list[tuple[bytes, bytes]] = []
    for f in sorted(files, key=lambda p: p.name.lower()):
        is_pe = f.suffix.lower() in (".sys", ".dll", ".exe")
        if is_pe:
            d_sha1 = pe_authenticode_digest(f, "sha1")
            d_sha256 = pe_authenticode_digest(f, "sha256")
        else:
            raw = f.read_bytes()
            d_sha1 = hashlib.sha1(raw).digest()
            d_sha256 = hashlib.sha256(raw).digest()

        common_attrs = [
            make_memberinfo2_attr(is_pe),
            make_namevalue_attr("OSAttr", 0x10010001, utf16le_nul("2:10.0")),
            make_namevalue_attr("File", 0x10010001, utf16le_nul(f.name.lower())),
        ]
        # 1) SHA-1 subject identifier entry (3 attributes, used by CryptCATAdmin / SetupAPI)
        entry_pairs.append((d_sha1, der_seq([der_oct(d_sha1), der_set(common_attrs)])))
        # 2) SHA-256 subject identifier entry (4 attributes with SPC_INDIRECT_DATA)
        attrs_256 = common_attrs + [make_spc_indirect_data_attr(is_pe, d_sha256)]
        entry_pairs.append((d_sha256, der_seq([der_oct(d_sha256), der_set(attrs_256)])))

    entry_pairs.sort(key=lambda pair: pair[0])
    entries = [der for _, der in entry_pairs]

    id_h = hashlib.sha256(pkg_dir.name.encode())
    for sid, _ in entry_pairs:
        id_h.update(sid)
    id_hash = id_h.digest()[:16]

    cat_exts = []
    for idx, hwid in enumerate(hwids, 1):
        cat_exts.append(make_namevalue_ext(f"HWID{idx}", 0x10010001, utf16le_nul(hwid.lower())))
    cat_exts.append(make_namevalue_ext("OS", 0x10010001, utf16le_nul("10_ARM64,Server10_ARM64")))

    now_utc = datetime.datetime.now(datetime.timezone.utc).strftime("%y%m%d%H%M%SZ")
    return der_seq([
        der_seq([der_oid(OID_CATALOG_LIST)]),
        der_oct(id_hash),
        der_utctime(now_utc),
        der_seq([der_oid(OID_CATALOG_LIST_MEMBER_V2), der_null()]),
        der_seq(entries),
        der_ctx(0, der_seq(cat_exts), constructed=True),
    ])


def _der_read_tlv(buf: bytes, off: int) -> tuple[int, int, int, int]:
    tag = buf[off]
    b1 = buf[off + 1]
    if b1 < 0x80:
        return tag, 2, b1, off + 2 + b1
    nlen = b1 & 0x7F
    vlen = int.from_bytes(buf[off + 2:off + 2 + nlen], "big")
    return tag, 2 + nlen, vlen, off + 2 + nlen + vlen


def _cert_issuer_and_serial(cert_der: bytes) -> tuple[bytes, bytes]:
    _, hl, _, _ = _der_read_tlv(cert_der, 0)
    _, thl, _, _ = _der_read_tlv(cert_der, hl)
    pos = hl + thl
    if cert_der[pos] == 0xA0:
        _, _, _, pos = _der_read_tlv(cert_der, pos)
    _, shl, svl, pos = _der_read_tlv(cert_der, pos)
    serial_der = cert_der[pos - shl - svl:pos]
    _, _, _, pos = _der_read_tlv(cert_der, pos)
    _, ihl, ivl, pos = _der_read_tlv(cert_der, pos)
    issuer_der = cert_der[pos - ihl - ivl:pos]
    return issuer_der, serial_der


def sign_cat(ctl_der: bytes, cert_pem: Path, key_pem: Path, out_cat: Path) -> None:
    with tempfile.TemporaryDirectory() as td:
        cert_der_path = Path(td) / "cert.der"
        subprocess.check_call([
            "openssl", "x509", "-in", str(cert_pem), "-outform", "DER", "-out", str(cert_der_path)
        ])
        cert_der = cert_der_path.read_bytes()
        issuer_der, serial_der = _cert_issuer_and_serial(cert_der)

        _, ctl_hl, _, _ = _der_read_tlv(ctl_der, 0)
        ctl_digest = hashlib.sha256(ctl_der[ctl_hl:]).digest()

        oid_signed_data = "1.2.840.113549.1.7.2"
        oid_content_type = "1.2.840.113549.1.9.3"
        oid_msg_digest = "1.2.840.113549.1.9.4"
        oid_rsa_enc = "1.2.840.113549.1.1.1"
        oid_spc_stmt = "1.3.6.1.4.1.311.2.1.11"
        oid_spc_opus = "1.3.6.1.4.1.311.2.1.12"
        oid_spc_indiv = "1.3.6.1.4.1.311.2.1.21"

        auth_attrs_list = [
            der_seq([der_oid(oid_spc_opus), der_set([der_seq([])])]),
            der_seq([der_oid(oid_content_type), der_set([der_oid(OID_CTL)])]),
            der_seq([der_oid(oid_spc_stmt), der_set([der_seq([der_oid(oid_spc_indiv)])])]),
            der_seq([der_oid(oid_msg_digest), der_set([der_oct(ctl_digest)])]),
        ]
        auth_attrs_set = der_set(auth_attrs_list)
        to_sign = Path(td) / "attrs.der"
        sig_path = Path(td) / "attrs.sig"
        to_sign.write_bytes(auth_attrs_set)
        subprocess.check_call([
            "openssl", "dgst", "-sha256", "-sign", str(key_pem),
            "-out", str(sig_path), str(to_sign)
        ])
        sig_bytes = sig_path.read_bytes()

        _, ahl, _, _ = _der_read_tlv(auth_attrs_set, 0)
        auth_attrs_implicit = der_ctx(0, auth_attrs_set[ahl:], constructed=True)

        sha256_alg = der_seq([der_oid(OID_SHA256), der_null()])
        rsa_alg = der_seq([der_oid(oid_rsa_enc), der_null()])
        signer_info = der_seq([
            der_int(1),
            der_seq([issuer_der, serial_der]),
            sha256_alg,
            auth_attrs_implicit,
            rsa_alg,
            der_oct(sig_bytes),
        ])

        encap_ctl = der_seq([
            der_oid(OID_CTL),
            der_ctx(0, ctl_der, constructed=True),
        ])

        signed_data = der_seq([
            der_int(1),
            der_set([sha256_alg]),
            encap_ctl,
            der_ctx(0, cert_der, constructed=True),
            der_set([signer_info]),
        ])
        pkcs7 = der_seq([
            der_oid(oid_signed_data),
            der_ctx(0, signed_data, constructed=True),
        ])
        out_cat.write_bytes(pkcs7)


def parse_inf_hwids(inf_path: Path) -> list[str]:
    hwids = []
    prefixes = ("ACPI\\", "PCI\\", "HID\\", "USB\\", "ROOT\\", "SWD\\", "BTH\\")
    for line in inf_path.read_text(errors="replace").splitlines():
        s = line.strip()
        if not s or s.startswith(";"):
            continue
        su = s.upper()
        if any(p in su for p in prefixes):
            for part in s.split(","):
                p = part.strip()
                if p.upper().startswith(prefixes) and p not in hwids:
                    hwids.append(p)
    return hwids


def main() -> int:
    if len(sys.argv) < 5:
        print("Usage: make_net_cat.py <pkg_dir> <out_cat> <cert_pem> <key_pem>", file=sys.stderr)
        return 2
    pkg_dir = Path(sys.argv[1])
    out_cat = Path(sys.argv[2])
    cert_pem = Path(sys.argv[3])
    key_pem = Path(sys.argv[4])

    files = [
        p for p in pkg_dir.iterdir()
        if p.is_file()
        and not p.name.startswith("._")
        and p.name != ".DS_Store"
        and p.suffix.lower() not in (".cat", ".cer", ".pnf")
    ]
    inf = next((p for p in files if p.suffix.lower() == ".inf"), None)
    hwids = parse_inf_hwids(inf) if inf else []
    ctl = build_ctl(pkg_dir, files, hwids)
    sign_cat(ctl, cert_pem, key_pem, out_cat)
    print(f"[OK] Dual-hash catalog: {out_cat} ({out_cat.stat().st_size} B, {len(files)} files, {len(files)*2} entries, hwids={hwids})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
