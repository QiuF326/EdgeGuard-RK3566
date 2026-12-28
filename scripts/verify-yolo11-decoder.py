#!/usr/bin/env python3
"""Independent NumPy reconstruction from dumped NPU heads, checked against C++."""

import argparse
import json
import pathlib
import re

import numpy as np

parser = argparse.ArgumentParser()
parser.add_argument("run")
args = parser.parse_args()
run = pathlib.Path(args.run)
meta = json.loads((run / "tensor-metadata.json").read_text())
heads = []
for attr in meta["outputs"]:
    a = (
        np.fromfile(run / attr["file"], np.int8)
        .reshape(attr["shape"])
        .astype(np.float32)
    )
    heads.append((a - attr["zp"]) * attr["scale"])
group = len(heads) // 3
boxes = []
scores = []
for branch in range(3):
    k = branch * group
    box = heads[k][0]
    score = heads[k + 1][0]
    gh, gw = score.shape[1:]
    chosen = (score.argmax(axis=0) == 0) & (score[0] >= meta["confidence"])
    if group == 3:
        chosen &= heads[k + 2][0, 0] >= meta["confidence"]
    rows, cols = np.where(chosen)
    if not len(rows):
        continue
    logits = box[:, rows, cols].T.reshape(-1, 4, 16)
    probabilities = np.exp(logits - logits.max(axis=2, keepdims=True))
    probabilities /= probabilities.sum(axis=2, keepdims=True)
    distance = (probabilities * np.arange(16, dtype=np.float32)).sum(axis=2)
    xy = np.stack((cols + 0.5, rows + 0.5), axis=1) * (640 / gw)
    coords = np.concatenate(
        (xy - distance[:, :2] * (640 / gw), xy + distance[:, 2:] * (640 / gw)), axis=1
    )
    coords[:, [0, 2]] = (coords[:, [0, 2]] - meta["pad_left"]) / meta["scale_x"]
    coords[:, [1, 3]] = (coords[:, [1, 3]] - meta["pad_top"]) / meta["scale_y"]
    boxes.extend(coords.tolist())
    scores.extend(score[0, rows, cols].tolist())
boxes = np.asarray(boxes, dtype=np.float32).reshape(-1, 4)
scores = np.asarray(scores)


def iou(a, b):
    inter = np.maximum(0, np.minimum(a[2:], b[2:]) - np.maximum(a[:2], b[:2])).prod()
    area = (
        np.maximum(0, a[2:] - a[:2]).prod()
        + np.maximum(0, b[2:] - b[:2]).prod()
        - inter
    )
    return float(inter / area) if area > 0 else 0


order = np.argsort(-scores, kind="stable")
kept = []
for i in order:
    if all(iou(boxes[i], boxes[j]) <= 0.45 for j in kept):
        kept.append(i)
    if len(kept) == 64:
        break
reference = boxes[kept].astype(int)
if len(reference):
    reference[:, [0, 2]] = reference[:, [0, 2]].clip(0, meta["source_width"] - 1)
    reference[:, [1, 3]] = reference[:, [1, 3]].clip(0, meta["source_height"] - 1)
    valid = (reference[:, 0] < reference[:, 2]) & (reference[:, 1] < reference[:, 3])
    reference = reference[valid]
    kept = [j for j, v in zip(kept, valid) if v]
cpp = [
    (float(p), [int(x) for x in (l, t, r, b)])
    for p, l, t, r, b in re.findall(
        r"PERSON confidence=([\d.]+) box=(-?\d+),(-?\d+),(-?\d+),(-?\d+)",
        (run / "pipeline.log").read_text(),
    )
]
ok = len(cpp) == len(reference)
matches = []
used = set()
for score, box in cpp:
    options = [
        (float(np.max(np.abs(reference[j] - box))), j)
        for j in range(len(reference))
        if j not in used
    ]
    if not options:
        ok = False
        break
    delta, j = min(options)
    used.add(j)
    diff = abs(score - scores[kept[j]])
    matches.append({"box_delta_max_px": delta, "score_delta": float(diff)})
    ok = ok and delta <= 2 and diff <= 1e-5
result = {
    "status": "PASS" if ok else "FAIL",
    "scope": "independent decode of same NPU output tensors; not a model accuracy claim",
    "cpp_person_count": len(cpp),
    "numpy_person_count": len(reference),
    "matches": matches,
}
(run / "decoder-parity.json").write_text(json.dumps(result, indent=2) + "\n")
print(json.dumps(result, indent=2))
raise SystemExit(0 if ok else 1)
