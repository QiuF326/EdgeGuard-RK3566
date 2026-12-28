#!/usr/bin/env python3
"""Independent bounded-memory RTSP/TCP client evidence, no GUI window."""

import argparse
import datetime
import hashlib
import json
import pathlib
import time

import av

p = argparse.ArgumentParser()
p.add_argument("destination", type=pathlib.Path)
p.add_argument("--seconds", type=int, default=12)
p.add_argument("--minimum-seconds", type=int, default=8)
p.add_argument("--identity", type=pathlib.Path)
p.add_argument("--url", required=True)
a = p.parse_args()
a.destination.mkdir(parents=True, exist_ok=True)
url = a.url
m = {
    "status": "RUNNING",
    "url": url,
    "transport": "TCP",
    "client": "Windows/PyAV " + av.__version__,
    "start_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    "scope": "remote video decode and PTS continuity; not glass-to-glass latency",
    "minimum_duration_seconds": a.minimum_seconds,
}
if a.identity:
    identity = json.loads(a.identity.read_text())
    m["board_run_id"] = identity["run_id"]
    m["board_binary_sha256"] = identity["binary_sha256"]
    m["identity_file_sha256"] = hashlib.sha256(a.identity.read_bytes()).hexdigest()
count = 0
timestamped = 0
startup_missing = 0
first_pts = None
last_pts = None
bad_pts = 0
large_gaps = 0
max_gap = 0
sizes = set()
begin = time.monotonic()
last_report = begin
failure = None
ended = False


def save():
    duration = 0 if first_pts is None else last_pts - first_pts
    m.update(
        decoded_frames=count,
        timestamped_frames=timestamped,
        startup_frames_without_pts=startup_missing,
        stream_duration_seconds=duration,
        stream_pts_fps=(timestamped - 1) / duration if duration > 0 else 0,
        dimensions=sorted(sizes),
        pts_errors_after_startup=bad_pts,
        pts_gaps_over_200ms=large_gaps,
        max_pts_gap_seconds=max_gap,
        elapsed_seconds=time.monotonic() - begin,
    )
    target = a.destination / "rtsp-client.json"
    temp = a.destination / "rtsp-client.tmp.json"
    temp.write_text(json.dumps(m, indent=2) + "\n", encoding="utf-8")
    temp.replace(target)


save()
try:
    with av.open(url, options={"rtsp_transport": "tcp"}, timeout=(8, 8)) as container:
        stream = container.streams.video[0]
        m["codec"] = stream.codec_context.name
        m["advertised_rate"] = str(stream.average_rate)
        for frame in container.decode(video=0):
            count += 1
            sizes.add((frame.width, frame.height))
            if frame.pts is None:
                # Joining a running RTSP stream can yield an initial decoded preroll frame
                # without a PTS. Count it explicitly; subsequent missing PTS remain errors.
                if first_pts is None and count <= 3:
                    startup_missing += 1
                else:
                    bad_pts += 1
            else:
                timestamped += 1
                stamp = float(frame.pts * frame.time_base)
                if first_pts is None:
                    first_pts = stamp
                if last_pts is not None:
                    gap = stamp - last_pts
                    bad_pts += int(gap <= 0)
                    large_gaps += int(gap > 0.2)
                    max_gap = max(max_gap, gap)
                last_pts = stamp
            if count == 1 or count % 7500 == 0:
                frame.to_image().save(a.destination / ("client-frame-%06d.jpg" % count))
            now = time.monotonic()
            if now - last_report >= 60:
                save()
                print(
                    json.dumps(
                        {
                            "frames": count,
                            "seconds": m["stream_duration_seconds"],
                            "pts_errors": bad_pts,
                        }
                    ),
                    flush=True,
                )
                last_report = now
            if now - begin >= a.seconds:
                break
        ended = True
except Exception as exc:
    failure = repr(exc)
save()
m["stop_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
m["stream_ended"] = ended
if failure:
    m["stream_end_exception"] = failure
duration = m["stream_duration_seconds"]
rate = m["stream_pts_fps"]
# An expected server close after the minimum observation window is recorded,
# rather than treating a normal hour-end TCP close as a decoding failure.
valid = (
    duration >= a.minimum_seconds
    and count >= a.minimum_seconds * 24
    and sizes == {(1280, 720)}
    and bad_pts == 0
    and 24.5 <= rate <= 25.5
    and large_gaps == 0
)
m["status"] = "PASS" if valid else "FAIL"
save()
print(json.dumps(m), flush=True)
raise SystemExit(0 if valid else 1)
