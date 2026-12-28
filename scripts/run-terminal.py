#!/usr/bin/env python3
"""Identity-first execution, bounded monitoring, and honest process-level results."""

import argparse
import datetime
import hashlib
import json
import os
import pathlib
import re
import signal
import subprocess
import time

from speaker import Speaker

root = pathlib.Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(allow_abbrev=False)
parser.add_argument("--run-label", default="terminal")
parser.add_argument("--binary", default=str(root / "build/edge_guard"))
parser.add_argument("--runtime-dir", default=str(root / "third_party/rknn-2.5"))
parser.add_argument("--run-timeout", type=int)
parser.add_argument("--speaker", choices=["off", "analog", "dry-run"], default="off")
args, extra = parser.parse_known_args()
if extra and extra[0] == "--":
    extra = extra[1:]
if not re.fullmatch("[A-Za-z0-9_-]+", args.run_label):
    parser.error("invalid run label")
binary = pathlib.Path(args.binary).resolve()
runtime = pathlib.Path(args.runtime_dir).resolve()


def option(name, default):
    result = default
    for i, v in enumerate(extra[:-1]):
        if v == name:
            result = extra[i + 1]
    return result


config_path = pathlib.Path(
    option("--config", str(root / "config/region.json"))
).resolve()
config = json.loads(config_path.read_text())
run_id = (
    args.run_label
    + "-"
    + datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    + "-"
    + str(os.getpid())
)
run = root / "artifacts" / run_id
run.mkdir(parents=True)


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


snapshot = run / "region-config.json"
snapshot.write_text(json.dumps(config, indent=2) + "\n")
model = pathlib.Path(
    option("--model", str(root / "models/yolo11n-int8-rk3566.rknn"))
).resolve()
for key in ["--model", "--config", "--check-image", "--replay-script"]:
    for i, v in enumerate(extra[:-1]):
        if v == key:
            extra[i + 1] = str(pathlib.Path(extra[i + 1]).resolve())
command = [
    str(binary),
    "--fps",
    "25",
    "--overlay",
    "nv12",
    *extra,
    "--model",
    str(model),
    "--config",
    str(snapshot),
]
source = [root / "CMakeLists.txt", *sorted((root / "src").rglob("*"))]
m = {
    "run_id": run_id,
    "task": "RK3566 optimized terminal validation",
    "start_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    "status": "RUNNING",
    "binary": str(binary),
    "binary_sha256": sha(binary),
    "arguments": command[1:],
    "kernel": subprocess.check_output(["uname", "-a"], text=True).strip(),
    "source_sha256": {str(p.relative_to(root)): sha(p) for p in source if p.is_file()},
    "model": str(model),
    "model_sha256": sha(model) if model.is_file() else None,
    "runtime": str(runtime / "librknnrt.so"),
    "runtime_sha256": sha(runtime / "librknnrt.so"),
    "region_config": config,
    "region_config_sha256": sha(snapshot),
    "result_ttl_ms": config["result_ttl_ms"],
    "capture_pool_frames": 8,
    "inference_pending_capacity": 1,
    "alarm_pending_capacity": 2,
    "camera": "OV5647; sensor1920x1080; ISP1280x720 NV12; target AE25, see media log",
    "network_impairment": "none",
    "rtsp_path": "/live/camera",
    "port": 8554,
    "rss_warmup_seconds": 60,
    "scope": "process result only; separate image/RTSP/performance/recovery/event evidence required",
}
m["version"] = subprocess.check_output(
    [str(binary), "--version"], text=True, timeout=8
).strip()
archive = root / "artifacts" / "versions" / m["version"] / "build.json"
if archive.exists():
    built = json.loads(archive.read_text())
    if built["binary_sha256"] != m["binary_sha256"]:
        raise SystemExit("Binary differs from the archived build with this version")
    m["build_source_lf_sha256"] = built["source_lf_sha256"]
    m["workspace_matches_build"] = built["source_lf_sha256"] == {
        str(p.relative_to(root)): hashlib.sha256(
            p.read_bytes().replace(b"\r\n", b"\n")
        ).hexdigest()
        for p in source
        if p.is_file()
    }
m["speaker_mode"] = args.speaker
speaker = Speaker(run, args.speaker)
m["capture_source"] = "replay" if "--replay-script" in extra else "camera"
if "--check-image" in extra or "--benchmark" in extra:
    m["capture_source"] = "still-image"
    m["camera"] = "not opened; static model test"
    image = pathlib.Path(
        option("--check-image", "/opt/rknn_yolov5_demo/model/bus.jpg")
    ).resolve()
    m["test_image"] = str(image)
    m["test_image_sha256"] = sha(image)
if m["capture_source"] == "replay":
    replay = pathlib.Path(option("--replay-script", "")).resolve()
    m["replay_script"] = str(replay)
    m["replay_sha256"] = sha(replay)
    m["replay_images_sha256"] = {}
    for line in replay.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        image = pathlib.Path(line.split(maxsplit=1)[1])
        image = image if image.is_absolute() else replay.parent / image
        image = image.resolve()
        m["replay_images_sha256"][str(image)] = sha(image)
    m["camera"] = "not used; explicitly marked replay of captured still images"
iq = pathlib.Path("/etc/iqfiles/ov5647_rpi-camera-v1_default.json")
if iq.exists():
    m["iq_sha256"] = sha(iq)
policy = pathlib.Path("/sys/class/devfreq/fde40000.npu")
m["npu_policy"] = {
    name: (policy / name).read_text().strip()
    for name in [
        "governor",
        "min_freq",
        "max_freq",
        "cur_freq",
        "available_frequencies",
    ]
    if (policy / name).exists()
}


def save():
    (run / "run-manifest.json").write_text(json.dumps(m, indent=2) + "\n")


save()
print(str(run), flush=True)

env = dict(os.environ)
env["LD_LIBRARY_PATH"] = str(runtime)
ldd = subprocess.run(["ldd", str(binary)], env=env, capture_output=True, text=True)
(run / "linked-libraries.log").write_text(ldd.stdout + ldd.stderr)
for name, cmd in [
    ("media-before", ["media-ctl", "-d", "/dev/media0", "-p"]),
    (
        "controls-before",
        [
            "v4l2-ctl",
            "-d",
            "/dev/v4l-subdev3",
            "--get-ctrl=exposure,analogue_gain,vertical_blanking,pixel_rate,horizontal_blanking",
        ],
    ),
]:
    if m["capture_source"] != "camera":
        break
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=8)
    (run / (name + ".log")).write_text(r.stdout + r.stderr)
    if name == "media-before" and (
        r.returncode
        or not re.search(
            r"entity \d+: m00_b_ov5647 1-0036[^\n]*\n(?:(?!entity ).)*?SGBRG10_1X10/1920x1080",
            r.stdout,
            re.S,
        )
    ):
        m["status"] = "CAMERA_MODE_REQUIRED"
        save()
        raise SystemExit(
            "Expected OV5647 1080p mode. See docs/setup.md before starting the camera."
        )
timeout = args.run_timeout
if timeout is None:
    timeout = int(option("--seconds", "120")) + 30
if timeout < 1:
    parser.error("run-timeout must be positive")
process = None
stop_signal = [0]
term_time = None
timed_out = False
samples = []


def stop(signum, frame):
    stop_signal[0] = signum
    if process is not None and process.poll() is None:
        process.terminate()


signal.signal(signal.SIGTERM, stop)
signal.signal(signal.SIGINT, stop)
begin = time.monotonic()
try:
    with (
        (run / "pipeline.log").open("w") as log,
        (run / "resources.csv").open("w", buffering=1) as csv,
    ):
        csv.write(
            "utc,elapsed_seconds,rss_kb,threads,fd_count,user_ticks,system_ticks,soc_temp_millic,npu_freq_hz\n"
        )
        speaker.start()
        process = subprocess.Popen(
            command,
            cwd=run,
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=log,
            stderr=subprocess.STDOUT,
        )
        (run / "process.pid").write_text(str(process.pid) + "\n")
        m["pid"] = process.pid
        save()
        while process.poll() is None:
            elapsed = time.monotonic() - begin
            if elapsed > timeout and not timed_out:
                timed_out = True
                process.terminate()
                term_time = time.monotonic()
            if stop_signal[0] and term_time is None:
                term_time = time.monotonic()
            if term_time is not None and time.monotonic() - term_time > 12:
                process.kill()
            try:
                proc = pathlib.Path("/proc") / str(process.pid)
                status = (proc / "status").read_text()
                rss = int(re.search(r"^VmRSS:\s+(\d+)", status, re.M)[1])
                threads = int(re.search(r"^Threads:\s+(\d+)", status, re.M)[1])
                fds = len(list((proc / "fd").iterdir()))
                stat = (proc / "stat").read_text().rsplit(")", 1)[1].split()
                utime = int(stat[11])
                stime = int(stat[12])
                samples.append((elapsed, rss))
                temperature = (
                    pathlib.Path("/sys/class/thermal/thermal_zone0/temp")
                    .read_text()
                    .strip()
                )
                frequency = (policy / "cur_freq").read_text().strip()
                csv.write(
                    datetime.datetime.now(datetime.timezone.utc).isoformat()
                    + f",{elapsed:.3f},{rss},{threads},{fds},{utime},{stime},{temperature},{frequency}\n"
                )
            except (FileNotFoundError, ProcessLookupError, TypeError):
                pass
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                pass
        m["exit_code"] = process.returncode
except BaseException as exc:
    m["exception"] = str(exc)
    if process is not None and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=12)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    m["exit_code"] = process.returncode if process else -1
finally:
    m["speaker"] = speaker.stop()
    m["elapsed_seconds"] = time.monotonic() - begin
    m["stop_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    m["timed_out"] = timed_out
    m["wrapper_signal"] = stop_signal[0]
    log = (
        (run / "pipeline.log").read_text(errors="replace")
        if (run / "pipeline.log").exists()
        else ""
    )
    for prefix, key in [
        ("POLICIES ", "margin_comparison"),
        ("FINAL ", "pipeline_metrics"),
        ("BENCH ", "benchmark_metrics"),
        ("STARTSTOP_FINAL ", "startstop_metrics"),
    ]:
        lines = [l for l in log.splitlines() if l.startswith(prefix)]
        if lines:
            m[key] = {
                k: float(v) if "." in v else int(v)
                for k, v in re.findall(r"(\w+)=(-?\d+(?:\.\d+)?)", lines[-1])
            }
    warm = [rss for elapsed, rss in samples if elapsed >= 60]
    if warm:
        m["rss_after_warmup"] = {
            "first_kb": warm[0],
            "last_kb": warm[-1],
            "max_kb": max(warm),
            "growth_max_kb": max(0, max(warm) - warm[0]),
            "sample_count": len(warm),
        }
    m["status"] = (
        "PROCESS_OK"
        if m["exit_code"] == 0 and not timed_out and "exception" not in m
        else "FAILED"
    )
    save()
    print(
        json.dumps(
            {
                "run_id": run_id,
                "status": m["status"],
                "exit_code": m["exit_code"],
                "elapsed_seconds": m["elapsed_seconds"],
            }
        ),
        flush=True,
    )
raise SystemExit(0 if m["status"] == "PROCESS_OK" else 1)
