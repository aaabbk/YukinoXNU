#!/usr/bin/env python3
"""Compare a host replay of LK with the resolved UniXNU board ADT."""
import argparse
import json
from pathlib import Path
import struct


def require(condition, message):
    if not condition:
        raise ValueError(message)


def decode(data):
    """Decode only complete, unambiguous little-endian Apple trees."""
    nodes = {}
    offset = 0

    def read(parent, depth):
        nonlocal offset
        require(depth < 16, "ADT depth")
        count, children = struct.unpack_from("<II", data, offset)
        offset += 8
        props = {}
        for _ in range(count):
            raw, size = struct.unpack_from("<32sI", data, offset)
            offset += 36
            name = raw.partition(b"\0")[0].decode("ascii")
            require(0 < len(name) < 32 and name not in props, f"bad ADT key {name!r}")
            require(offset + size <= len(data), f"truncated {name}")
            props[name] = data[offset:offset + size]
            offset += (size + 3) & ~3
        name = props["name"]
        require(name.endswith(b"\0") and b"\0" not in name[:-1] and b"/" not in name and len(name) > 1,
                "bad ADT name")
        path = parent.rstrip("/") + "/" + name[:-1].decode("ascii") if depth else "/"
        require(path not in nodes, f"duplicate {path}")
        nodes[path] = props
        for _ in range(children):
            read(path, depth + 1)

    read("", 0)
    require(offset == len(data), "trailing or truncated ADT")
    return nodes


def check(reference, actual, args):
    # The board describes all eight PEs with cpu0 running. LK transfers
    # ownership to cpu7; only its state may differ from the reference.
    expected = {f"/cpus/cpu{i}" for i in range(8)}
    require({p for p in reference if p.startswith("/cpus/")} == expected, "board CPU count")
    for i in range(8):
        cpu = reference[f"/cpus/cpu{i}"]
        require(cpu["reg"] == struct.pack("<I", i << 8), "board CPU affinity")
        require(cpu["timebase-frequency"] == struct.pack("<I", 13000000), "board timer")
        require(cpu["state"] == (b"waiting\0" if i else b"running\0"), "board CPU state")
    prime = "/cpus/cpu7"
    require({p for p in actual if p.startswith("/cpus/")} == {prime}, "only CPU7")
    require(actual[prime]["reg"] == struct.pack("<I", 0x700), "CPU7 affinity")
    require(actual[prime]["compatible"] == b"arm,cortex-x4\0" and
            actual[prime]["cluster-type"] == struct.pack("<I", ord("P")), "CPU7 type")
    require(actual[prime]["state"] == b"running\0", "CPU7 not running")
    require(actual[prime].keys() == reference[prime].keys(), "CPU7 properties")
    require("/yukino-memory" not in actual, "legacy sparse-memory contract")
    # Addresses in the C fixture point into an anonymous host allocation.
    # Its assertions check the translation and the physical reservation map.
    variable = {"dram-base", "random-seed", "unique-chip-id"}
    checked = 0
    for path, properties in reference.items():
        if path in expected and path != prime:
            continue
        require(path in actual, f"missing {path}")
        for key, value in properties.items():
            found = actual[path].get(key)
            if path == prime and key == "state":
                value = b"running\0"
            if path == "/arm-io/intc" and key == "interrupt-controller":
                # XNU pe_arm_map_interrupt_controller() looks up the string
                # value "master"; the UniXNU generator encodes the DTS flag
                # as an empty property. The loader must emit the Apple form.
                require(found == b"master\0",
                        "/arm-io/intc interrupt-controller must be the string master")
                checked += 1
                continue
            same = (found and len(found) == len(value) and any(found)
                    if path == "/chosen" and key in variable else found == value)
            require(same, f"{path} {key} differs from resolved UniXNU ADT")
            checked += 1

    # XNU IODT indexes interrupt parents by AAPL,phandle; keep the FDT
    # phandle value and expose the same handle under Apple's spelling.
    intc = actual["/arm-io/intc"]
    require(intc.get("AAPL,phandle") == reference["/arm-io/intc"]["phandle"],
            "/arm-io/intc AAPL,phandle must equal phandle")
    checked += 1

    chosen = actual["/chosen"]
    require(chosen["boot-args"] == args + b" yukino-src=collection\0", "command line")
    require([w for w in args.split() if w.startswith(b"cpus=")] == [b"cpus=1"], "cpus=1")
    require(chosen["boot-manifest-hash"].hex() ==
            "6e1dbce5b46f04a92ecd66ac867637aceabef14a84c519fd523b3f08ec3e51ee"
            "ac57403f49945ff864a94a8b5f14d789", "D83 BuildManifest.plist")
    memory = actual["/chosen/memory-map"]
    for key, size in (("BootArgs", 1152), ("DeviceTree", None)):
        address, length = struct.unpack("<QQ", memory[key])
        require(address and length and (size is None or size == length), key)
    alias = actual["/arm-io/gic"]
    require(set(alias) == {"name", "reg"} and alias["reg"] == actual["/arm-io/intc"]["reg"],
            "GIC register alias")
    storage = actual["/yukino-storage"]
    require(storage["read-only"] == struct.pack("<I", 1) and "root-partition" not in storage,
            "legacy storage must stay read-only")
    return {"host_replay": True, "device_tested": False, "reference_properties": checked,
            "cpu_count": 1, "boot_affinity": "0x700", "timebase_hz": 13000000,
            "model": actual["/"]["model"][:-1].decode(),
            "adt_bytes": struct.unpack("<QQ", memory["DeviceTree"])[1]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("replay", type=Path)
    parser.add_argument("kernel_args", type=Path)
    options = parser.parse_args()
    blob = options.replay.read_bytes()
    result = check(decode(options.reference.read_bytes()), decode(blob),
                   options.kernel_args.read_bytes().rstrip(b"\n"))
    require(result["adt_bytes"] == len(blob), "DeviceTree length")
    print(json.dumps(result, indent=2))
