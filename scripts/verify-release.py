"""Verify a local tag, normalized source digests and optionally a board executable."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys

version = sys.argv[1] if len(sys.argv) > 1 else Path("VERSION").read_text().strip()
import re

if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
    raise SystemExit("Expected X.Y.Z")
tag = "v" + version


def read(name):
    return subprocess.check_output(["git", "show", f"{tag}:{name}"])


summary = json.loads(read(f"docs/{version}.json"))
if summary["version"] != version or read("VERSION").decode().strip() != version:
    raise SystemExit("version mismatch")
for name, expected in summary["source_lf_sha256"].items():
    if hashlib.sha256(read(name).replace(b"\r\n", b"\n")).hexdigest() != expected:
        raise SystemExit(f"source mismatch: {name}")
if len(sys.argv) > 2:
    exe = Path(sys.argv[2])
    if hashlib.sha256(exe.read_bytes()).hexdigest() != summary["binary_sha256"]:
        raise SystemExit("binary mismatch")
print(
    tag,
    "verified",
    len(summary["source_lf_sha256"]),
    "sources",
    "and binary" if len(sys.argv) > 2 else "(binary not supplied)",
)
