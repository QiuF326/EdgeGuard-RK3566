"""Optional notification on the analog output only. Never alter mixer levels."""

import json
import math
import struct
import subprocess
import threading
import wave
from pathlib import Path


def make_beep(path):
    rate = 44100
    length = rate // 4
    with wave.open(str(path), "wb") as sound:
        sound.setparams((1, 2, rate, 0, "NONE", ""))
        samples = (
            int(
                2600
                * min(1, i / 440, (length - 1 - i) / 440)
                * math.sin(2 * math.pi * 880 * i / rate)
            )
            for i in range(length)
        )
        sound.writeframes(struct.pack("<" + "h" * length, *samples))


def play(sound):
    subprocess.run(
        ["paplay", "--device=AudioCodec-Playback", "--volume=55000", str(sound)],
        timeout=6,
        check=True,
        capture_output=True,
    )


class Speaker:
    def __init__(self, run, mode):
        self.run = run
        self.mode = mode
        self.done = threading.Event()
        self.worker = threading.Thread(target=self.watch, daemon=True)
        self.stats = dict(mode=mode, requests=0, played=0, failed=0, coalesced=0)

    def start(self):
        if self.mode != "off":
            self.worker.start()

    def stop(self):
        self.done.set()
        if self.worker.ident is not None:
            self.worker.join(timeout=7)
        return dict(self.stats, worker_alive=self.worker.is_alive())

    def watch(self):
        index = self.run / "events" / "events.jsonl"
        sound = self.run / "alert.wav"
        cursor = 0
        try:
            voice = Path(__file__).resolve().parents[1] / "config/entry.wav"
            if voice.is_file():
                sound = voice
                self.stats["cue"] = "entry.wav"
            else:
                make_beep(sound)
                self.stats["cue"] = "tone"
            while True:
                finishing = self.done.wait(0.1)
                pending = 0
                if index.is_file():
                    with index.open("rb") as f:
                        f.seek(cursor)
                        for line in f:
                            if not line.endswith(b"\n"):
                                break
                            cursor += len(line)
                            event = json.loads(line)
                            if event["source"] == "camera" or self.mode == "dry-run":
                                pending += 1
                if pending:
                    self.stats["requests"] += pending
                    self.stats["coalesced"] += pending - 1
                    if self.mode == "analog":
                        try:
                            play(sound)
                            self.stats["played"] += 1
                            print("SPEAKER_PLAYED", sound.name, flush=True)
                        except (OSError, subprocess.SubprocessError) as err:
                            self.stats["failed"] += 1
                            self.stats["error"] = str(err)
                if finishing:
                    return
        except Exception as err:
            self.stats["failed"] += 1
            self.stats["error"] = str(err)
