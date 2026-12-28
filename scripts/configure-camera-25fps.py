#!/usr/bin/env python3
"""Configure the existing sensor mode and fixed-rate AE; require fixed 25 FPS IQ."""

import datetime
import hashlib
import json
import os
import pathlib
import subprocess

root = pathlib.Path(__file__).resolve().parents[1]
if os.geteuid() != 0:
    raise SystemExit(
        "Run with sudo to restart the vendor 3A service for sensor mode setup"
    )
run = (
    root
    / "artifacts"
    / (
        "camera-25fps-"
        + datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        + "-"
        + str(os.getpid())
    )
)
run.mkdir(parents=True)
iq = pathlib.Path("/etc/iqfiles/ov5647_rpi-camera-v1_default.json")

m = {
    "task": "existing OV5647 1080p sensor mode + fixed25 AE + 720p ISP",
    "start_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    "status": "RUNNING",
    "kernel_changed": False,
}


def save():
    (run / "run-manifest.json").write_text(json.dumps(m, indent=2) + "\n")


def cmd(argv, name, check=True):
    r = subprocess.run(argv, capture_output=True, text=True, timeout=15)
    (run / (name + ".log")).write_text(repr(argv) + "\n" + r.stdout + "\n" + r.stderr)
    if check and r.returncode:
        raise RuntimeError(name + ": " + r.stdout + r.stderr)
    return r


stopped = False
old = iq.read_bytes()
m["iq_before_sha256"] = hashlib.sha256(old).hexdigest()
save()
try:
    busy = cmd(["fuser", "-s", "/dev/video0"], "camera-in-use", False)
    if busy.returncode == 0:
        raise RuntimeError(
            "camera is in use; stop the project capture process before mode setup"
        )

    data = json.loads(old)
    count = [0]

    def fixed(o):
        if isinstance(o, dict):
            for k, v in o.items():
                if k == "AecFrameRateMode":
                    v["isFpsFix"] = 1
                    v["FpsValue"] = 25
                    count[0] += 1
                fixed(v)
        elif isinstance(o, list):
            for v in o:
                fixed(v)

    fixed(data)
    if count[0] != 1:
        raise RuntimeError("unexpected IQ frame-rate block count: " + str(count[0]))
    if data != json.loads(old):
        raise RuntimeError(
            "IQ must already use fixed 25 FPS. No persistent IQ edits are made."
        )
    cmd(["systemctl", "stop", "rkaiq_3A.service"], "3a-stop")
    stopped = True
    size = "1920x1080"
    for i, (name, pad, code) in enumerate(
        [
            ("m00_b_ov5647 1-0036", 0, "SGBRG10_1X10"),
            ("rockchip-csi2-dphy1", 0, "SGBRG10_1X10"),
            ("rkisp-csi-subdev", 0, "SGBRG10_1X10"),
            ("rkisp-isp-subdev", 0, "SGBRG10_1X10"),
            ("rkisp-isp-subdev", 2, "YUYV8_2X8"),
        ]
    ):
        cmd(
            [
                "media-ctl",
                "-d",
                "/dev/media0",
                "-V",
                '"'
                + name
                + '":'
                + str(pad)
                + " [fmt:"
                + code
                + "/"
                + size
                + " field:none]",
            ],
            "format-" + str(i),
        )
        if name == "rkisp-isp-subdev":
            cmd(
                [
                    "media-ctl",
                    "-d",
                    "/dev/media0",
                    "-V",
                    '"' + name + '":' + str(pad) + " [crop:(0,0)/" + size + "]",
                ],
                "crop-" + str(i),
            )
    cmd(
        ["v4l2-ctl", "-d", "/dev/v4l-subdev3", "--set-ctrl=vertical_blanking=273"],
        "vblank",
    )
    cmd(["systemctl", "start", "rkaiq_3A.service"], "3a-start")
    stopped = False
    cmd(["media-ctl", "-d", "/dev/media0", "-p"], "media-after")
    m.update(
        status="CONFIGURED_REQUIRES_CAPTURE_VERIFICATION",
        iq_after_sha256=hashlib.sha256(iq.read_bytes()).hexdigest(),
        iq_frame_rate_blocks=count[0],
    )
except BaseException as exc:
    m.update(status="FAILED", error=str(exc))
    # Only restart a 3A service stopped during configuration.
    try:
        if stopped:
            cmd(["systemctl", "start", "rkaiq_3A.service"], "3a-recovery")
    except BaseException as restore:
        m["restore_error"] = str(restore)
finally:
    m["stop_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    save()
    print(str(run))
    print(json.dumps(m, indent=2))
raise SystemExit(0 if m["status"].startswith("CONFIGURED") else 1)
