"""Generate a deterministic translation stress test, without bundling input images."""

import argparse
import json
from pathlib import Path

import cv2

parser = argparse.ArgumentParser()
parser.add_argument("image", type=Path)
parser.add_argument("output", type=Path)
args = parser.parse_args()
image = cv2.imread(str(args.image))
if image is None:
    raise SystemExit("Cannot read test image")
args.output.mkdir(exist_ok=False, parents=True)
frame = cv2.resize(image, (1280, 720))
for shift in [0, 32, 50]:
    moved = cv2.copyMakeBorder(frame, 0, 0, shift, 0, cv2.BORDER_REPLICATE)[:, :1280]
    if not cv2.imwrite(str(args.output / f"shift-{shift}.png"), moved):
        raise RuntimeError("Cannot save test frame")
config = json.loads(
    (Path(__file__).resolve().parents[1] / "config/region.json").read_text()
)
config.update(region_id="bus-stress", rect=[448 / 1280, 0.2, 506 / 1280, 1.0])
(args.output / "region.json").write_text(json.dumps(config, indent=2))
# Hold longer than cooldown to distinguish actual latch behavior from rate limiting.
segments = [(11000, 0), (2500, 32), (11000, 0), (2500, 50), (2000, 0)]
(args.output / "sequence.txt").write_text(
    "".join(f"{ms} shift-{dx}.png\n" for ms, dx in segments)
)
