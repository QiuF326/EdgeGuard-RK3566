"""Keep a verified, non-overwriting copy of each successful application link."""

from pathlib import Path
import hashlib
import json
import re
import shutil
import subprocess
import sys
import datetime

root = Path(__file__).resolve().parents[1]
exe = Path(sys.argv[1]).resolve()
version = subprocess.check_output([exe, "--version"], text=True, timeout=8).strip()
if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
    raise ValueError("missing build identity")
dest = root / "artifacts" / "versions" / version
if not dest.is_dir():
    raise RuntimeError("missing reserved build number")
archive = dest / "edge_guard"
digest = hashlib.sha256(exe.read_bytes()).hexdigest()
with exe.open("rb") as src, archive.open("xb") as out:
    shutil.copyfileobj(src, out)
if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
    raise IOError("binary archive mismatch")
archive.chmod(0o500)
files = [root / "CMakeLists.txt", *sorted((root / "src").rglob("*"))]
info = {
    "version": version,
    "binary_sha256": digest,
    "archived_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    "source_lf_sha256": {
        str(p.relative_to(root)): hashlib.sha256(
            p.read_bytes().replace(b"\r\n", b"\n")
        ).hexdigest()
        for p in files
        if p.is_file()
    },
}
with (dest / "build.json").open("x") as f:
    json.dump(info, f, indent=2)
print("ARCHIVED", version, digest)
