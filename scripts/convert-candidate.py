"""Convert a pinned ONNX into a fresh, isolated RK3566 experiment directory."""

import argparse
import json
from pathlib import Path

from prepare_candidates import PINS, sha, split
from rknn.api import RKNN


def main():
    p = argparse.ArgumentParser()
    p.add_argument("model", choices=["yolov8n", "yolo26n"])
    p.add_argument("calibration", type=Path)
    p.add_argument("output", type=Path)
    a = p.parse_args()
    source = Path(a.model + ".onnx")
    if sha(source) != PINS[a.model]:
        raise ValueError("Incomplete or wrong ONNX")
    listing = a.calibration.resolve()
    images = [Path(s) for s in listing.read_text().splitlines() if s.strip()]
    if len(images) != 128 or not all(i.is_absolute() and i.is_file() for i in images):
        raise ValueError("Expected 128 absolute calibration paths")
    a.output.mkdir(exist_ok=False)
    manifest = {
        "name": a.model,
        "source": PINS[a.model],
        "calibration": [sha(i) for i in images],
        "status": "pending",
    }
    record = a.output / "conversion.json"
    record.write_text(json.dumps(manifest, indent=2))
    if a.model == "yolo26n":
        split(source, a.output / "heads.onnx")
        source = a.output / "heads.onnx"
    runtime = RKNN(verbose=False)
    dest = a.output / (a.model + ".rknn")
    try:

        def check(rc, stage):
            if rc != 0:
                raise RuntimeError(f"{stage} returned {rc}")

        check(
            runtime.config(
                mean_values=[[0, 0, 0]],
                std_values=[[255, 255, 255]],
                target_platform="rk3566",
                optimization_level=3,
                quantized_dtype="asymmetric_quantized-8",
            ),
            "config",
        )
        check(runtime.load_onnx(model=str(source)), "load")
        check(runtime.build(do_quantization=True, dataset=str(listing)), "build")
        check(runtime.export_rknn(str(dest)), "export")
        manifest.update(
            status="converted_requires_validation", sha256=sha(dest), graph=sha(source)
        )
    except Exception as e:
        manifest.update(status="failed", error=str(e))
        raise
    finally:
        record.write_text(json.dumps(manifest, indent=2))
        runtime.release()


if __name__ == "__main__":
    main()
