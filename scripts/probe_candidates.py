"""Compare existing models after isolated conversions finish. No camera access."""

import csv
import hashlib
import json
import os
import subprocess
import time
from pathlib import Path
from statistics import mean


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def measure(folder, name, model):
    image = Path("/opt/rknn_yolov5_demo/model/bus.jpg")
    runtime = Path("../../third_party/rknn-2.5").resolve()
    probe = Path("probe").resolve()
    result = folder / name
    if (
        subprocess.run(
            ["pgrep", "-x", "edge_guard"], check=False, capture_output=True
        ).returncode
        != 1
    ):
        raise RuntimeError("Board in use or process status unavailable")
    info = {
        "model": sha(model),
        "image": sha(image),
        "runtime": sha(runtime / "librknnrt.so"),
        "probe": sha(probe),
        "start": time.time(),
    }
    metadata = folder / (name + ".json")
    metadata.write_text(json.dumps(info, indent=2))
    with (folder / (name + ".log")).open("x") as log:
        subprocess.run(
            [probe, model, image, result],
            env={**os.environ, "LD_LIBRARY_PATH": str(runtime)},
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=90,
            check=True,
        )
    with (result / "timings.csv").open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 100:
        raise RuntimeError("incomplete timing sample")
    info["stop"] = time.time()
    for k in rows[0]:
        values = sorted(float(row[k]) for row in rows)
        info[k] = [mean(values), values[94]]
    metadata.write_text(json.dumps(info, indent=2))
    print(name, info["total_ms"], flush=True)


def main():
    root = Path("comparison-" + str(time.time_ns()))
    root.mkdir()
    for name in ["yolo11n", "yolov8n", "yolo26n"]:
        try:
            model = Path("../../models/yolo11n-int8-rk3566.rknn")
            if name != "yolo11n":
                model = Path(name + "-int8") / (name + ".rknn")
                record = json.loads((model.parent / "conversion.json").read_text())
                if record["status"] != "converted_requires_validation" or record[
                    "sha256"
                ] != sha(model):
                    raise ValueError("candidate not ready")
            measure(root, name, model)
        except (
            OSError,
            ValueError,
            RuntimeError,
            subprocess.SubprocessError,
            KeyError,
        ) as exc:
            print(name, "UNVERIFIED", exc, flush=True)


if __name__ == "__main__":
    main()
