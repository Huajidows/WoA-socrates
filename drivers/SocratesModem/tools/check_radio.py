"""Check both stock FAT16 modem images and their MDTs against the Socrates DT."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

from radio_dtb import inspect_dtb

MODULE = Path(__file__).resolve().parents[1]
REGIONS = {"modem": "mpss_region", "modem_dtb": "q6_mpss_dtb_region", "ipa_fws": "ipa_fw_region"}


def digest(file):
    with file.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check_image(plan, folder, name, region):
    def part(index):
        return folder / f"{name}.b{index:02d}"

    mdt = folder / (name + ".mdt")
    cmd = [plan, mdt, str(region["base"]), str(region["size"])]
    lines = subprocess.check_output(cmd, text=True).splitlines()
    header, hash_idx, extent, reloc = map(int, lines[0].split())
    if part(0).stat().st_size != header or mdt.read_bytes() != part(0).read_bytes() + part(hash_idx).read_bytes():
        raise ValueError(f"{name}: metadata mismatch")
    segments = []
    for line in lines[1:]:
        idx, offset, size, mem = map(int, line.split())
        file = part(idx)
        if (size and file.stat().st_size != size) or (not size and file.exists() and file.stat().st_size):
            raise ValueError(f"{file.name}: unexpected segment size")
        segments.append(dict(index=idx, offset=offset, file_bytes=size, memory_bytes=mem,
                             sha256=digest(file) if size else None))
    print(f"{name}: {len(segments)} segments, {extent:#x}/{region['size']:#x} bytes")
    return dict(base=region["base"], extent=extent, relocatable=bool(reloc),
                mdt_sha256=digest(mdt), segments=segments)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backup", type=Path)
    parser.add_argument("--dtb", type=Path, default=MODULE.parents[2] / "fdt.dtb")
    parser.add_argument("--out", type=Path, default=MODULE.parents[2] / "out" / "SocratesModem")
    parser.add_argument("--seven-zip", default="7z")
    args = parser.parse_args()
    dt = inspect_dtb(args.dtb)
    if not dt["model"].endswith(" socrates") or dt["conflicts"]:
        raise ValueError("Wrong model or overlapping reserved memory")
    regions = {}
    for name, key in REGIONS.items():
        region, = [r for r in dt["regions"] if r["name"].split("@")[0] == key]
        if not region["no_map"] or region["status"] not in ("ok", "okay"):
            raise ValueError("Inactive or unreserved " + key)
        regions[name] = region
    sums = {file: sha for sha, file in (line.split("  ", 1) for line in
            (args.backup / "SHA256SUMS").read_text().splitlines())}
    args.out.mkdir(parents=True, exist_ok=True)
    plan = (args.out / "plan.exe").resolve()
    subprocess.run(["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    MODULE / "tools" / "plan.c", "-o", plan], check=True)
    report = {"dt": dt, "dt_sha256": digest(args.dtb), "slots": {}}
    for slot in ("a", "b"):
        image = args.backup / f"modem_{slot}.img"
        sha = digest(image)
        if sums[image.name] != sha:
            raise ValueError(f"{image.name}: backup SHA-256 mismatch")
        print(f"{image.name} SHA-256 OK")
        with tempfile.TemporaryDirectory(dir=args.out.resolve()) as tmp:
            subprocess.run([args.seven_zip, "e", str(image.resolve()), "-o"+tmp,
                            *(f"image/{name}.*" for name in REGIONS)],
                           stdout=subprocess.DEVNULL, check=True)
            report["slots"][slot] = dict(sha256=sha, images={
                name: check_image(plan, Path(tmp), name, region) for name, region in regions.items()
            })
    report["same_radio_images"] = report["slots"]["a"]["images"] == report["slots"]["b"]["images"]
    print("Matching radio images:", report["same_radio_images"])
    dest = args.out / "radio_report.json"
    dest.write_text(json.dumps(report, indent=2)+"\n", encoding="utf-8")


if __name__ == "__main__":
    main()
