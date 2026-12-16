"""Extract modem-related resources from a flattened device tree blob."""

from __future__ import annotations

import json
import struct
from pathlib import Path
from typing import Any

FDT_MAGIC = 0xD00DFEED
FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9

_REGION_MARKERS = (
    "mpss",
    "modem",
    "ipa_fw",
    "ipa-fw",
    "ipa_gsi",
    "ipa-gsi",
    "rmtfs",
)


def _align4(value: int) -> int:
    return (value + 3) & ~3


def _strings(value: bytes) -> list[str]:
    return [part.decode("utf-8", errors="replace") for part in value.rstrip(b"\0").split(b"\0") if part]


def _cells(value: bytes) -> list[int]:
    if len(value) % 4:
        raise ValueError("device-tree cell property is not 32-bit aligned")
    return list(struct.unpack(f">{len(value) // 4}I", value))


def _cell_number(cells: list[int]) -> int:
    result = 0
    for cell in cells:
        result = (result << 32) | cell
    return result


def _parse(data: bytes) -> dict[str, dict[str, bytes]]:
    if len(data) < 40:
        raise ValueError("truncated DTB header")
    header = struct.unpack_from(">10I", data)
    magic, total, struct_off, strings_off, _, _, _, _, strings_size, struct_size = header
    if magic != FDT_MAGIC:
        raise ValueError("invalid DTB magic")
    if total > len(data) or struct_off + struct_size > total or strings_off + strings_size > total:
        raise ValueError("DTB section lies outside the file")

    nodes: dict[str, dict[str, bytes]] = {}
    stack: list[str] = []
    pos = struct_off
    end_struct = struct_off + struct_size
    while pos + 4 <= end_struct:
        token = struct.unpack_from(">I", data, pos)[0]
        pos += 4
        if token == FDT_BEGIN_NODE:
            end = data.find(b"\0", pos, end_struct)
            if end < 0:
                raise ValueError("unterminated DTB node name")
            stack.append(data[pos:end].decode("utf-8", errors="replace"))
            pos = _align4(end + 1)
            nodes["/" + "/".join(part for part in stack if part)] = {}
        elif token == FDT_END_NODE:
            if not stack:
                raise ValueError("unbalanced DTB node")
            stack.pop()
        elif token == FDT_PROP:
            if pos + 8 > end_struct or not stack:
                raise ValueError("malformed DTB property")
            length, name_offset = struct.unpack_from(">2I", data, pos)
            pos += 8
            if pos + length > end_struct or name_offset >= strings_size:
                raise ValueError("DTB property lies outside its section")
            name_start = strings_off + name_offset
            name_end = data.find(b"\0", name_start, strings_off + strings_size)
            if name_end < 0:
                raise ValueError("unterminated DTB property name")
            path = "/" + "/".join(part for part in stack if part)
            nodes[path][data[name_start:name_end].decode("ascii")] = data[pos : pos + length]
            pos = _align4(pos + length)
        elif token == FDT_NOP:
            continue
        elif token == FDT_END:
            return nodes
        else:
            raise ValueError(f"unknown DTB token {token}")
    raise ValueError("DTB structure has no end token")


def _status(props: dict[str, bytes]) -> str:
    values = _strings(props.get("status", b""))
    return values[0] if values else "okay"


def _u32(props: dict[str, bytes], name: str, default: int) -> int:
    raw = props.get(name)
    return _cells(raw)[0] if raw else default


def _parent(path: str) -> str:
    parent = path.rsplit("/", 1)[0]
    return parent or "/"


def _reg_tuples(
    path: str, props: dict[str, bytes], nodes: dict[str, dict[str, bytes]]
) -> list[tuple[int, int]]:
    raw = props.get("reg")
    if not raw:
        return []
    parent_props = nodes.get(_parent(path), {})
    address_cells = _u32(parent_props, "#address-cells", 2)
    size_cells = _u32(parent_props, "#size-cells", 1)
    width = address_cells + size_cells
    cells = _cells(raw)
    if width <= 0 or len(cells) % width:
        raise ValueError(f"invalid reg property on {path}")
    result = []
    for offset in range(0, len(cells), width):
        base = _cell_number(cells[offset : offset + address_cells])
        size = _cell_number(cells[offset + address_cells : offset + width])
        result.append((base, size))
    return result


def inspect_dtb(path: str | Path) -> dict[str, Any]:
    """Return JSON-compatible modem and IPA resources from *path*."""

    nodes = _parse(Path(path).read_bytes())
    root = nodes.get("/", {})
    all_reserved: list[dict[str, Any]] = []
    for node_path, props in nodes.items():
        if not node_path.startswith("/reserved-memory/"):
            continue
        for index, (base, size) in enumerate(_reg_tuples(node_path, props, nodes)):
            name = node_path.rsplit("/", 1)[-1]
            if index:
                name = f"{name}[{index}]"
            all_reserved.append(
                {
                    "name": name,
                    "base": base,
                    "size": size,
                    "status": _status(props),
                    "no_map": "no-map" in props,
                    "phandle": _u32(props, "phandle", _u32(props, "linux,phandle", 0)),
                }
            )
    all_reserved.sort(key=lambda item: (item["base"], item["name"]))
    by_phandle = {item["phandle"]: item["name"] for item in all_reserved if item["phandle"]}

    radio_nodes = []
    referenced_names: set[str] = set()
    for node_path, props in sorted(nodes.items()):
        compatible = _strings(props.get("compatible", b""))
        lower_path = node_path.lower()
        if not (
            any("modem-pas" in value.lower() for value in compatible)
            or "qcom,ipa" in compatible
            or "rmtfs" in lower_path
        ):
            continue
        memory_handles = _cells(props.get("memory-region", b""))
        memory_regions = [by_phandle[handle] for handle in memory_handles if handle in by_phandle]
        referenced_names.update(memory_regions)
        radio_nodes.append(
            {
                "path": node_path,
                "compatible": compatible,
                "status": _status(props),
                "memory_regions": memory_regions,
                "registers": [
                    {"base": base, "size": size}
                    for base, size in _reg_tuples(node_path, props, nodes)
                ],
            }
        )

    regions = [
        {key: item[key] for key in ("name", "base", "size", "status", "no_map")}
        for item in all_reserved
        if any(marker in item["name"].lower() for marker in _REGION_MARKERS)
        or item["name"] in referenced_names
    ]
    for node in radio_nodes:
        if "rmtfs" not in node["path"].lower():
            continue
        for index, register in enumerate(node["registers"]):
            regions.append(
                {
                    "name": "rmtfs" if not index else f"rmtfs[{index}]",
                    "base": register["base"],
                    "size": register["size"],
                    "status": node["status"],
                    "no_map": False,
                    "address_kind": "shared-memory-offset",
                }
            )

    conflicts = []
    active = [item for item in all_reserved if item["size"] and item["status"] != "disabled"]
    for index, first in enumerate(active):
        first_end = first["base"] + first["size"]
        for second in active[index + 1 :]:
            if second["base"] >= first_end:
                break
            second_end = second["base"] + second["size"]
            overlap_start = max(first["base"], second["base"])
            overlap_end = min(first_end, second_end)
            if overlap_start < overlap_end:
                conflicts.append(
                    {
                        "first": first["name"],
                        "second": second["name"],
                        "base": overlap_start,
                        "size": overlap_end - overlap_start,
                    }
                )

    return {
        "model": (_strings(root.get("model", b"")) or [""])[0],
        "compatible": _strings(root.get("compatible", b"")),
        "regions": regions,
        "radio_nodes": radio_nodes,
        "rmtfs_regions": [region["name"] for region in regions if "rmtfs" in region["name"].lower()],
        "conflicts": conflicts,
    }


def main() -> None:
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", type=Path)
    args = parser.parse_args()
    print(json.dumps(inspect_dtb(args.dtb), indent=2))


if __name__ == "__main__":
    main()
