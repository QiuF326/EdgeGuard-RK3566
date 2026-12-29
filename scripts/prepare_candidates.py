"""Verify pinned models and split the one-to-one head before RKNN conversion."""

import argparse
import hashlib
import json
from pathlib import Path

import cv2
import numpy as np
import onnx
import onnxruntime as ort

PINS = {
    "yolo26n": "2e947b787d9e787b93a16772a5f55b1d4d8c4d86f53146149c5d6a642442d6f7",
    "yolov8n": "0c8716701f471067932b797eeb67c8e5db47c693c2557c881d7679ec12e21bc5",
    "yolo11n": "62a3751662e06c678debb54b113c211d918f245ea6d3aea0b09fc418b8fc7705",
}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def split(source, dest):
    graph = onnx.load(source).graph
    names = {n.name: n.output[0] for n in graph.node}
    outputs = [names["/model.23/Mul_2"], names["/model.23/Sigmoid"]]
    onnx.utils.extract_model(str(source), str(dest), [graph.input[0].name], outputs)
    onnx.checker.check_model(str(dest))


def tensor(img):
    h, w = img.shape[:2]
    scale = min(640 / w, 640 / h)
    x, y = round(w * scale), round(h * scale)
    left, top = (640 - x) // 2, (640 - y) // 2
    canvas = np.full((640, 640, 3), 114, np.uint8)
    canvas[top : top + y, left : left + x] = cv2.resize(img, (x, y))
    return (
        np.ascontiguousarray(
            canvas[:, :, ::-1].transpose(2, 0, 1)[None], dtype=np.float32
        )
        / 255
    )


def run(model, inputs):
    opts = ort.SessionOptions()
    opts.intra_op_num_threads = 2
    s = ort.InferenceSession(str(model), opts, providers=["CPUExecutionProvider"])
    return [s.run(None, {s.get_inputs()[0].name: x}) for x in inputs]


def check_pairs(original, split_outputs, threshold):
    boxes, scores = split_outputs
    if boxes.shape != (1, 4, 8400) or scores.shape != (1, 80, 8400):
        raise ValueError("Unexpected one-to-one output shapes")
    ref = original[0][0]
    index = (ref[:, 5] == 0) & (ref[:, 4] >= threshold)
    ref = ref[index, :5]
    # Match one class per location, as in the deployment policy.
    keep = (scores[0].argmax(axis=0) == 0) & (scores[0, 0] >= threshold)
    pred = np.column_stack((boxes[0].T[keep], scores[0, 0, keep]))
    pred = pred[np.argsort(-pred[:, 4])]
    if len(ref) != len(pred):
        raise ValueError(f"person count changed {len(ref)} vs {len(pred)}")
    np.testing.assert_allclose(ref[:, :4], pred[:, :4], rtol=0, atol=0.02)
    np.testing.assert_allclose(ref[:, 4], pred[:, 4], rtol=0, atol=1e-5)
    return {
        "people": len(ref),
        "max_box_delta": float(np.max(abs(ref[:, :4] - pred[:, :4]), initial=0)),
        "max_score_delta": float(np.max(abs(ref[:, 4] - pred[:, 4]), initial=0)),
    }


def main():
    p = argparse.ArgumentParser()
    p.add_argument("directory", type=Path)
    p.add_argument("image", type=Path)
    args = p.parse_args()
    root = args.directory
    paths = {k: root / (k + ".onnx") for k in PINS}
    for k, path in paths.items():
        if sha(path) != PINS[k]:
            raise ValueError("Unexpected model digest: " + k)
        onnx.checker.check_model(str(path))
    img = cv2.imread(str(args.image))
    if img is None:
        raise ValueError("Missing test image")
    dest = root / "yolo26n-heads.onnx"
    split(paths["yolo26n"], dest)
    cases = {
        "original": img,
        "mirror": cv2.flip(img, 1),
        "dim": (img * 0.5).astype(np.uint8),
        "wide": cv2.resize(img, (1280, 720)),
        "blank": np.zeros((720, 1280, 3), np.uint8),
    }
    inputs = [tensor(img) for img in cases.values()]
    ref = run(paths["yolo26n"], inputs)
    out = run(dest, inputs)
    results = {name: check_pairs(a, b, 0.35) for name, a, b in zip(cases, ref, out)}
    if not results["original"]["people"]:
        raise ValueError("Need positive example")
    shapes = {}
    for k in ("yolov8n", "yolo11n"):
        heads = run(paths[k], inputs[:1])[0]
        shapes[k] = [list(t.shape) for t in heads]
        if shapes[k] != [[1, c, g, g] for g in (80, 40, 20) for c in (64, 80, 1)]:
            raise ValueError(k + " layout mismatch")
    report = {
        "scope": "ONNX CPU graph checks only; no RK3566 performance or accuracy claims",
        "inputs": PINS,
        "image_sha256": sha(args.image),
        "split_sha256": sha(dest),
        "layouts": shapes,
        "yolo26n": results,
    }
    (root / "graph-check.json").write_text(json.dumps(report, indent=2))
    print(results)


if __name__ == "__main__":
    main()
