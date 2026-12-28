#!/usr/bin/env python3
"""Resolve actual live DT resources; do not infer wiring from another board."""

import json
import os
import pathlib
import struct

base = pathlib.Path("/sys/firmware/devicetree/base")


def cells(p):
    b = p.read_bytes()
    return list(struct.unpack(">" + str(len(b) // 4) + "I", b))


def string(p):
    return p.read_bytes().rstrip(b"\0").decode(errors="replace")


handles = {}
for folder, _, files in os.walk(base):
    if "phandle" in files:
        handles[cells(pathlib.Path(folder) / "phandle")[0]] = pathlib.Path(folder)
node = (pathlib.Path("/sys/bus/i2c/devices/1-0036/of_node")).resolve()
clock = handles[cells(node / "clocks")[0]]
gpio = cells(node / "pwdn-gpios")
controller = handles[gpio[0]]
endpoint = node / "port/endpoint"
remote = handles[cells(endpoint / "remote-endpoint")[0]]
report = {
    "sensor_node": str(node.relative_to(base)),
    "compatible": string(node / "compatible"),
    "i2c_address": cells(node / "reg"),
    "clock": {
        "node": str(clock.relative_to(base)),
        "name": string(node / "clock-names"),
        "frequency_hz": cells(clock / "clock-frequency")[0],
    },
    "pwdn_gpio": {
        "controller": str(controller.relative_to(base)),
        "pin_index": gpio[1],
        "flags": gpio[2],
    },
    "reset_gpio_present": (node / "reset-gpios").exists(),
    "supply_properties": [p.name for p in node.iterdir() if p.name.endswith("-supply")],
    "mipi": {
        "data_lanes": cells(endpoint / "data-lanes"),
        "remote_endpoint": str(remote.relative_to(base)),
        "remote_points_back": cells(remote / "remote-endpoint")[0]
        == cells(endpoint / "phandle")[0],
    },
}
print(json.dumps(report, indent=2))
