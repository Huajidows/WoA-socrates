"""Extract the Socrates modem and ADSP SMEM/GLINK topology from a DTB."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Any

from radio_dtb import _cells, _parse, _reg_tuples, _status, _strings


def _one(values: bytes | None, default: int = 0) -> int:
    cells = _cells(values) if values else []
    return cells[0] if cells else default


def _phandles(nodes: dict[str, dict[str, bytes]]) -> dict[int, str]:
    result: dict[int, str] = {}
    for path, props in nodes.items():
        value = _one(props.get("phandle"), _one(props.get("linux,phandle")))
        if value:
            if value in result:
                raise ValueError(f"duplicate phandle {value}")
            result[value] = path
    return result


def _reference(handle: int, paths: dict[int, str]) -> dict[str, Any]:
    return {"phandle": handle, "path": paths.get(handle)}


def _interrupts_extended(
    value: bytes, nodes: dict[str, dict[str, bytes]], paths: dict[int, str]
) -> list[dict[str, Any]]:
    cells = _cells(value)
    output = []
    offset = 0
    while offset < len(cells):
        handle = cells[offset]
        parent = paths.get(handle)
        if not parent:
            raise ValueError(f"unknown interrupt phandle {handle}")
        width = _one(nodes[parent].get("#interrupt-cells"))
        if not width or offset + 1 + width > len(cells):
            raise ValueError("malformed interrupts-extended")
        output.append({**_reference(handle, paths), "cells": cells[offset + 1 : offset + 1 + width]})
        offset += 1 + width
    return output


def _named(items: list[dict[str, Any]], names: list[str]) -> list[dict[str, Any]]:
    if len(items) != len(names):
        raise ValueError("interrupt names and specifiers differ in length")
    return [{"name": name, **item} for name, item in zip(names, items)]


def _regions(
    handles: list[int], nodes: dict[str, dict[str, bytes]], paths: dict[int, str]
) -> list[dict[str, Any]]:
    result = []
    for handle in handles:
        path = paths.get(handle)
        if not path:
            raise ValueError(f"unknown memory phandle {handle}")
        result.append(
            {
                **_reference(handle, paths),
                "registers": [
                    {"base": base, "size": size}
                    for base, size in _reg_tuples(path, nodes[path], nodes)
                ],
            }
        )
    return result


def _edge(
    kind: str, remoteproc: str, nodes: dict[str, dict[str, bytes]], paths: dict[int, str]
) -> dict[str, Any]:
    rproc = nodes[remoteproc]
    edge_path = remoteproc + "/glink-edge"
    edge = nodes[edge_path]
    qrtr_path = next(
        path for path in nodes if path.startswith(edge_path + "/") and path.endswith("_qrtr")
    )
    qrtr = nodes[qrtr_path]
    mailbox = _cells(edge["mboxes"])
    irq_parent = _one(edge.get("interrupt-parent"))
    interrupts = _interrupts_extended(rproc["interrupts-extended"], nodes, paths)
    names = _strings(rproc["interrupt-names"])

    smp2p_path = next(
        path
        for path, props in nodes.items()
        if path.count("/") == 2
        and "qcom,smp2p" in _strings(props.get("compatible", b""))
        and _one(props.get("qcom,remote-pid")) == _one(edge.get("qcom,remote-pid"))
    )
    smp2p = nodes[smp2p_path]
    slave_path = smp2p_path + "/slave-kernel"
    master_path = smp2p_path + "/master-kernel"
    state = _cells(rproc["qcom,smem-states"])
    return {
        "kind": kind,
        "remoteproc": {
            "path": remoteproc,
            "compatible": _strings(rproc.get("compatible", b"")),
            "status": _status(rproc),
            "registers": [
                {"base": base, "size": size}
                for base, size in _reg_tuples(remoteproc, rproc, nodes)
            ],
            "memory_regions": _regions(_cells(rproc["memory-region"]), nodes, paths),
            "interrupts": _named(interrupts, names),
            "smem_states": [
                {
                    "name": _strings(rproc["qcom,smem-state-names"])[0],
                    **_reference(state[0], paths),
                    "index": state[1],
                }
            ],
        },
        "edge": {
            "path": edge_path,
            "remote_pid": _one(edge.get("qcom,remote-pid")),
            "transport": (_strings(edge.get("transport", b"")) or [""])[0],
            "label": (_strings(edge.get("label", b"")) or [""])[0],
            "glink_label": (_strings(edge.get("qcom,glink-label", b"")) or [""])[0],
            "mailbox": {
                **_reference(mailbox[0], paths),
                "client": mailbox[1],
                "signal": mailbox[2],
                "name": (_strings(edge.get("mbox-names", b"")) or [""])[0],
            },
            "interrupt": {
                **_reference(irq_parent, paths),
                "cells": _cells(edge["interrupts"]),
            },
        },
        "qrtr": {
            "path": qrtr_path,
            "channels": _strings(qrtr.get("qcom,glink-channels", b"")),
            "intents": [
                {"size": cells[index], "count": cells[index + 1]}
                for cells in [_cells(qrtr["qcom,intents"])]
                for index in range(0, len(cells), 2)
            ],
            "low_latency": "qcom,low-latency" in qrtr,
            "no_wake_services": _cells(qrtr.get("qcom,no-wake-svc", b"")),
        },
        "smp2p": {
            "path": smp2p_path,
            "local_pid": _one(smp2p.get("qcom,local-pid")),
            "remote_pid": _one(smp2p.get("qcom,remote-pid")),
            "smem_items": _cells(smp2p["qcom,smem"]),
            "mailbox": _cells(smp2p["mboxes"]),
            "interrupt_parent": _reference(_one(smp2p.get("interrupt-parent")), paths),
            "interrupts": _cells(smp2p["interrupts"]),
            "slave": _reference(_one(nodes[slave_path].get("phandle")), paths),
            "master": _reference(_one(nodes[master_path].get("phandle")), paths),
        },
    }


def inspect_glink(path: str | Path) -> dict[str, Any]:
    nodes = _parse(Path(path).read_bytes())
    paths = _phandles(nodes)
    ipcc_path = next(
        path for path, props in nodes.items() if "qcom,ipcc" in _strings(props.get("compatible", b""))
    )
    smem_path = next(
        path for path, props in nodes.items() if "qcom,smem" in _strings(props.get("compatible", b""))
    )
    smem_handle = _cells(nodes[smem_path]["memory-region"])[0]
    smem_region = _regions([smem_handle], nodes, paths)[0]
    ipcc = nodes[ipcc_path]
    modem = _edge("modem", "/soc/remoteproc-mss@04080000", nodes, paths)
    adsp = _edge("adsp", "/soc/remoteproc-adsp@03000000", nodes, paths)
    candidates = [
        {"name": "IPCC", "base": base, "size": size, "purpose": "mailbox and interrupt controller"}
        for base, size in _reg_tuples(ipcc_path, ipcc, nodes)
    ]
    candidates += [
        {
            "name": "SMEM",
            "base": region["base"],
            "size": region["size"],
            "purpose": "shared-memory allocator backing modem and ADSP GLINK",
        }
        for region in smem_region["registers"]
    ]
    candidates += [
        {
            "name": "MPSS remoteproc control",
            "base": region["base"],
            "size": region["size"],
            "purpose": "remote processor control register range",
        }
        for region in modem["remoteproc"]["registers"]
    ]
    return {
        "model": (_strings(nodes["/"].get("model", b"")) or [""])[0],
        "controllers": {
            "ipcc": {
                "path": ipcc_path,
                "phandle": _one(ipcc.get("phandle")),
                "registers": [
                    {"base": base, "size": size}
                    for base, size in _reg_tuples(ipcc_path, ipcc, nodes)
                ],
                "parent_irq": _cells(ipcc["interrupts"]),
            },
            "smem": {
                "path": smem_path,
                "phandle": _one(nodes[smem_path].get("phandle")),
                "memory_region": smem_region,
                "hwlocks": _cells(nodes[smem_path]["hwlocks"]),
            },
        },
        "modem": modem,
        "adsp": adsp,
        "comparison": {
            "same_ipcc": modem["edge"]["mailbox"]["phandle"] == adsp["edge"]["mailbox"]["phandle"],
            "same_intents": modem["qrtr"]["intents"] == adsp["qrtr"]["intents"],
            "mailbox_clients": {"modem": modem["edge"]["mailbox"]["client"], "adsp": adsp["edge"]["mailbox"]["client"]},
            "remote_pids": {"modem": modem["edge"]["remote_pid"], "adsp": adsp["edge"]["remote_pid"]},
        },
        "windows_probe_candidates": candidates,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    content = json.dumps(inspect_glink(args.dtb), indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(content, encoding="utf-8")
    else:
        print(content, end="")


if __name__ == "__main__":
    main()
