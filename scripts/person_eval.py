"""Evaluate person-only ONNX detections on a YOLO detection split."""

import argparse
import json
from pathlib import Path

import cv2
import numpy as np
import onnxruntime as ort
from prepare_candidates import PINS, sha, tensor


def overlap(a, b):
    area = lambda x: np.maximum(0, x[2:] - x[:2]).prod()
    common = np.maximum(0, np.minimum(a[2:], b[2:]) - np.maximum(a[:2], b[:2])).prod()
    return common / max(1e-10, area(a) + area(b) - common)


def match(pred, truth):
    remaining = list(truth)
    tp = 0
    for row in sorted(pred, key=lambda x: -x[4]):
        scores = [overlap(row[:4], gt) for gt in remaining]
        if scores and max(scores) >= 0.5:
            remaining.pop(int(np.argmax(scores)))
            tp += 1
    return np.array([tp, len(pred) - tp, len(remaining)])


def decode(heads, threshold):
    if len(heads) == 2:
        boxes, scores = heads
        if boxes.shape != (1, 4, 8400) or scores.shape != (1, 80, 8400):
            raise ValueError("Unexpected output layout")
        keep = (scores[0, 0] >= threshold) & (scores[0].argmax(axis=0) == 0)
        candidates = np.column_stack((boxes[0].T[keep], scores[0, 0, keep]))
        return candidates[np.argsort(-candidates[:, 4], kind="stable")][:64]
    if len(heads) != 9:
        raise ValueError("Expected 9 DFL outputs")
    candidates = []
    for k in (0, 3, 6):
        logits, prob, gate = [head[0] for head in heads[k : k + 3]]
        stride = 640 / prob.shape[-1]
        y, x = np.where(
            (prob[0] >= threshold) & (gate[0] >= threshold) & (prob.argmax(axis=0) == 0)
        )
        dist = logits[:, y, x].T.reshape(-1, 4, 16)
        weight = np.exp(dist - dist.max(axis=2, keepdims=True))
        edges = (weight @ np.arange(16)) / weight.sum(axis=2)
        center = np.column_stack((x, y)) + 0.5
        boxes = np.column_stack((center - edges[:, :2], center + edges[:, 2:])) * stride
        candidates.extend(np.column_stack((boxes, prob[0, y, x])))
    kept = []
    for row in sorted(candidates, key=lambda v: -v[4]):
        if all(overlap(row[:4], r[:4]) <= 0.45 for r in kept):
            kept.append(row)
        if len(kept) == 64:
            break
    return np.asarray(kept).reshape(-1, 5)


def labels(path):
    out = []
    for line in path.read_text().splitlines():
        if not line.strip():
            continue
        c, x, y, w, h = map(float, line.split())
        if not (
            c.is_integer()
            and c >= 0
            and 0 <= x <= 1
            and 0 <= y <= 1
            and 0 < w <= 1
            and 0 < h <= 1
        ):
            raise ValueError(f"Invalid annotation in {path}")
        if c == 0:
            out.append(np.clip([x - w / 2, y - h / 2, x + w / 2, y + h / 2], 0, 1))
    return out


def unpad(rows, h, w):
    scale = min(640 / w, 640 / h)
    size = np.array([round(w * scale), round(h * scale)] * 2)
    out = rows.copy().astype(float)
    out[:, :4] = np.clip((out[:, :4] - (640 - size) // 2) / size, 0, 1)
    return out[(out[:, 2] > out[:, 0]) & (out[:, 3] > out[:, 1])]


def region(rows):
    return [r for r in rows if 0.25 <= (r[0] + r[2]) / 2 <= 0.75 and 0.2 <= r[3] <= 1]


def restore(rows, left, right, width):
    out = rows.copy()
    out[:, [0, 2]] = (out[:, [0, 2]] * (right - left) + left) / width
    return out


def main():
    p = argparse.ArgumentParser()
    p.add_argument("models", type=Path)
    p.add_argument("dataset", type=Path)
    p.add_argument("--split", default="val")
    p.add_argument("--thresholds", type=float, nargs="+", default=[0.2, 0.35, 0.5])
    p.add_argument(
        "--crop", action="store_true", help="Use middle 62.5% of image width"
    )
    args = p.parse_args()
    if not all(0 < t < 1 for t in args.thresholds):
        p.error("invalid confidence")
    images = sorted(
        f
        for f in (args.dataset / "images" / args.split).iterdir()
        if f.suffix.lower() in (".jpg", ".png", ".jpeg")
    )
    if not images:
        p.error("no images")
    check = json.loads((args.models / "graph-check.json").read_text())
    report = {
        "scope": "ONNX CPU only; IoU >= 0.5; class 0; counts TP FP FN",
        "images": len(images),
        "crop": args.crop,
        "region": [0.25, 0.2, 0.75, 1.0],
        "models": {},
    }
    for name, digest in PINS.items():
        if name == "yolo26n":
            digest = check["split_sha256"]
            name += "-heads"
        path = args.models / (name + ".onnx")
        if sha(path) != digest:
            raise ValueError("Unexpected graph " + name)
        session = ort.InferenceSession(str(path), providers=["CPUExecutionProvider"])
        totals = {str(t): np.zeros(3, dtype=int) for t in args.thresholds}
        zones = {key: np.zeros(3, dtype=int) for key in totals}
        cases = []
        for image in images:
            label = args.dataset / "labels" / args.split / (image.stem + ".txt")
            gt = labels(label)
            img = cv2.imread(str(image))
            if img is None:
                raise ValueError("Unreadable image")
            width = img.shape[1]
            left = round(width * 3 / 16) if args.crop else 0
            right = width - left
            img = img[:, left:right]
            heads = session.run(None, {session.get_inputs()[0].name: tensor(img)})
            predictions = unpad(decode(heads, min(args.thresholds)), *img.shape[:2])
            predictions = restore(predictions, left, right, width)
            case = {"image": sha(image), "label": sha(label), "counts": {}}
            for key in totals:
                selected = predictions[predictions[:, 4] >= float(key)]
                counts = match(selected, gt)
                zone = match(region(selected), region(gt))
                zones[key] += zone
                case.setdefault("zone", {})[key] = zone.tolist()
                case["counts"][key] = counts.tolist()
                totals[key] += counts
            cases.append(case)
        total = {k: v.tolist() for k, v in totals.items()}
        report["models"][name] = {"sha256": digest, "total": total, "cases": cases}
        report["models"][name]["zone"] = {k: v.tolist() for k, v in zones.items()}
        print(name, total, "region", report["models"][name]["zone"])
    (
        args.models / ("person-crop.json" if args.crop else "person-eval.json")
    ).write_text(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
