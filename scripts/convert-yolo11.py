#!/usr/bin/env python3
"""Pinned public ONNX -> RK3566 INT8, with calibration and conversion identity."""

import datetime
import hashlib
import json
import os
import pathlib
import time
import zipfile

root = pathlib.Path(__file__).resolve().parents[1]
run = (
    root
    / "artifacts"
    / (
        "convert-yolo11-"
        + datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        + "-"
        + str(os.getpid())
    )
)
run.mkdir(parents=True)
print("CONVERT_RUN=" + str(run), flush=True)
onnx_path = root / "models/yolo11n.onnx"
target = root / "models/yolo11n-int8-rk3566.rknn"
m = {
    "task": "YOLO11n INT8 conversion",
    "start_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    "status": "RUNNING",
    "onnx_sha256": hashlib.sha256(onnx_path.read_bytes()).hexdigest(),
    "onnx_source": "airockchip/rknn_model_zoo/examples/yolo11/model/yolo11n.onnx",
    "target_platform": "rk3566",
    "input_size": [640, 640],
    "mean_values": [[0, 0, 0]],
    "std_values": [[255, 255, 255]],
    "quantized_dtype": "asymmetric_quantized-8",
}


def save():
    (run / "run-manifest.json").write_text(json.dumps(m, indent=2) + "\n")


save()
rknn = None
try:
    import cv2
    import numpy as np
    import onnx
    from rknn.api import RKNN

    graph = onnx.load(str(onnx_path))
    m["onnx_outputs"] = [
        {"name": o.name, "shape": [d.dim_value for d in o.type.tensor_type.shape.dim]}
        for o in graph.graph.output
    ]
    if (
        m["onnx_sha256"]
        != "62a3751662e06c678debb54b113c211d918f245ea6d3aea0b09fc418b8fc7705"
    ):
        raise RuntimeError("Unexpected YOLO11n model digest")
    if (
        hashlib.sha256((root / ".tools/coco128.zip").read_bytes()).hexdigest()
        != "61e5e3028863d8ffc3b81d6a514603954889f0edd5e4b44c4ce60b2da99aeb8e"
    ):
        raise RuntimeError("Unexpected calibration archive digest")
    dataset = run / "coco128"
    if not dataset.exists():
        with zipfile.ZipFile(root / ".tools/coco128.zip") as z:
            z.extractall(run)
    images = sorted(dataset.glob("images/train2017/*.jpg"))
    if len(images) < 100:
        raise RuntimeError("expected at least 100 public calibration images")
    calibration = run / "calibration"
    calibration.mkdir()
    entries = []
    for i, path in enumerate(images):
        image = cv2.imread(str(path))
        h, w = image.shape[:2]
        ratio = min(640 / w, 640 / h)
        rw, rh = round(w * ratio), round(h * ratio)
        resized = cv2.resize(image, (rw, rh))
        canvas = np.full((640, 640, 3), 114, np.uint8)
        top = (640 - rh) // 2
        left = (640 - rw) // 2
        canvas[top : top + rh, left : left + rw] = resized
        out = calibration / (str(i).zfill(4) + ".png")
        if not cv2.imwrite(str(out), canvas):
            raise RuntimeError("Cannot write calibration input")
        entries.append(str(out))
    listing = run / "calibration.txt"
    listing.write_text("\n".join(entries) + "\n")
    m["calibration_count"] = len(entries)
    m["calibration_source"] = (
        "ultralytics/assets v0.0.0 coco128.zip; public images, 640 letterbox114"
    )
    m["calibration_archive_sha256"] = hashlib.sha256(
        (root / ".tools/coco128.zip").read_bytes()
    ).hexdigest()
    save()
    rknn = RKNN(verbose=True)

    def check(rc, stage):
        if rc != 0:
            raise RuntimeError(stage + " failed: " + str(rc))

    check(
        rknn.config(
            mean_values=[[0, 0, 0]],
            std_values=[[255, 255, 255]],
            target_platform="rk3566",
            optimization_level=3,
            quantized_dtype="asymmetric_quantized-8",
        ),
        "config",
    )
    check(rknn.load_onnx(model=str(onnx_path)), "load_onnx")
    begin = time.monotonic()
    check(rknn.build(do_quantization=True, dataset=str(listing)), "build")
    m["build_seconds"] = time.monotonic() - begin
    check(rknn.export_rknn(str(target)), "export_rknn")
    m["model_sha256"] = hashlib.sha256(target.read_bytes()).hexdigest()
    m["model_bytes"] = target.stat().st_size
    m["status"] = "CONVERTED_REQUIRES_DEVICE_VALIDATION"
except BaseException as exc:
    import traceback

    m["status"] = "FAILED"
    m["error"] = str(exc)
    traceback.print_exc()
finally:
    if rknn is not None:
        rknn.release()
    m["stop_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    save()
    print(json.dumps(m, indent=2), flush=True)
raise SystemExit(0 if m["status"].startswith("CONVERTED") else 1)
