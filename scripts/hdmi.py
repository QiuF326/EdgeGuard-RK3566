#!/usr/bin/env python3
"""Local HDMI console. Own only the child started here, never open a second V4L2 fd."""

import argparse
import re
import signal
import subprocess
import sys
import time
from pathlib import Path
import gi
import threading
import tempfile
from speaker import play, make_beep

gi.require_version("Gdk", "3.0")
gi.require_version("Gtk", "3.0")
gi.require_version("Gst", "1.0")
gi.require_version("GstVideo", "1.0")
gi.require_version("GdkX11", "3.0")
from gi.repository import Gdk, GLib, Gst, GstVideo, Gtk

ROOT = Path(__file__).resolve().parents[1]
Gst.init(None)
CSS = b"""
window {background:#0c151c;}
label {font: 19px 'Noto Sans CJK SC'; color:#c9d9df;}
#brand {font:bold 32px 'Noto Sans CJK SC';color:white;}
#minor {font: 17px 'Noto Sans CJK SC';color:#90aabb;}
#title {font:bold 22px 'Noto Sans CJK SC';color:white;}
#accent {font:bold 29px 'Noto Sans CJK SC';color:#65e3c2;}
#metric {font:bold 28px 'DejaVu Sans Mono';color:#ecf4f6;}
#panel {background:#16252f;border-radius:12px;}
#video {background:black;}
button {background:#213746;color:#ecf4f6;border:0;border-radius:7px;padding:10px 19px;font:bold 17px 'Noto Sans CJK SC';}
button:hover {background:#345367;}
button:disabled {color:#7b8d97;background:#172832;}
#start {background:#63deb9;color:#092621;}
#start:disabled {background:#243e40;color:#73978e;}
"""


def label(value, style="minor"):
    w = Gtk.Label(label=value, xalign=0)
    w.set_name(style)
    return w


def box(vertical=False, gap=12):
    return Gtk.Box(
        orientation=Gtk.Orientation.VERTICAL
        if vertical
        else Gtk.Orientation.HORIZONTAL,
        spacing=gap,
    )


def fields(line):
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)}


class Console:
    def __init__(self, args):
        self.args = args
        self.proc = self.pipe = None
        self.closing = False
        self.player_started = False

        self.window = Gtk.Window(title="EdgeGuard | RK3566")
        self.window.set_position(Gtk.WindowPosition.CENTER)
        self.window.set_resizable(False)
        self.window.connect("delete-event", self.quit)
        self.window.connect("key-press-event", self.key)
        css = Gtk.CssProvider()
        css.load_from_data(CSS)
        Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), css, 600)
        page = box(True, 20)
        page.set_border_width(30)
        self.window.add(page)
        bar = box(False, 24)
        bar.add(label("界哨   /   EdgeGuard", "brand"))
        self.version = subprocess.check_output(
            [ROOT / "build/edge_guard", "--version"], text=True
        ).strip()
        bar.add(label("RK3566    ·    YOLO11n  INT8    /    v" + self.version))
        self.clock = label("")
        bar.pack_end(self.clock, False, False, 0)
        page.add(bar)
        content = box(False, 22)
        page.add(content)
        self.video = Gtk.DrawingArea()
        self.video.set_name("video")
        self.video.set_size_request(1280, 720)
        content.add(self.video)
        panel = box(True, 10)
        panel.set_size_request(380, 720)
        panel.set_name("panel")
        column = box(True, 12)
        column.set_border_width(23)
        panel.add(column)
        content.add(panel)
        self.source = label("本地监视器")
        self.state = label("待启动", "accent")
        self.rate = label("—  /  —", "metric")
        self.events = label("—", "metric")
        self.counts = {}
        for item in [
            self.source,
            self.state,
            Gtk.Separator(),
            label("检测  /  编码     FPS"),
            self.rate,
            label("已保存事件     次"),
            self.events,
            Gtk.Separator(),
            label("同帧退出边界对照", "title"),
            label("外扩距离                         告警次数"),
        ]:
            column.add(item)
        for margin in (0, 16, 32, 48):
            row = box()
            self.counts[margin] = label("—", "metric")
            row.pack_start(
                label(
                    f"{margin:02d} px" + ("    主规则" if margin == 32 else ""),
                    "title" if margin == 32 else "minor",
                ),
                False,
                False,
                0,
            )
            row.pack_end(self.counts[margin], False, False, 0)
            column.add(row)
        self.sound = Gtk.CheckButton(label="3.5 mm 音箱提醒")
        self.sound.set_active(args.speaker)
        column.pack_end(self.sound, False, False, 0)
        footer = box(False, 14)
        self.info = label("摄像头与回放互斥   ·   Esc 退出")
        self.info.set_max_width_chars(55)
        self.info.set_ellipsize(3)
        footer.pack_start(self.info, True, True, 0)
        self.buttons = []
        for name, callback in [
            ("启动摄像头", lambda *_: self.start("camera")),
            ("边界回放", lambda *_: self.start("demo")),
            ("停止", self.stop),
            ("退出", self.quit),
        ]:
            btn = Gtk.Button(label=name)
            btn.connect("clicked", callback)
            self.buttons.append(btn)
            footer.add(btn)
        test = Gtk.Button(label="音箱自检")
        test.connect("clicked", self.test_sound)
        footer.add(test)
        self.buttons[0].set_name("start")
        page.add(footer)
        self.window.show_all()
        self.controls(False)
        self.tick()
        GLib.timeout_add(250, self.tick)
        if args.start:
            GLib.idle_add(self.start, args.start)

    def test_sound(self, button):
        button.set_sensitive(False)
        button.set_label("播放中")

        def finish(message):
            button.set_label(message)
            button.set_sensitive(True)
            return False

        def worker():
            try:
                with tempfile.TemporaryDirectory() as folder:
                    path = ROOT / "config/entry.wav"
                    if not path.exists():
                        path = Path(folder) / "test.wav"
                        make_beep(path)
                    play(path)
                GLib.idle_add(finish, "已送出 · 再试")
            except Exception as exc:
                print("AUDIO_ERROR", exc, flush=True)
                GLib.idle_add(finish, "播放失败 · 重试")

        threading.Thread(target=worker, daemon=True).start()

    def key(self, window, event):
        if event.keyval == Gdk.KEY_Escape:
            return self.quit()
        return False

    def controls(self, running):
        self.buttons[0].set_sensitive(not running)
        self.buttons[1].set_sensitive(
            not running and (ROOT / "artifacts/stress/sequence.txt").is_file()
        )
        self.buttons[2].set_sensitive(running)
        self.sound.set_sensitive(not running)

    def start(self, kind):
        if self.proc:
            return False
        replay = kind == "demo"
        speaker = (
            "dry-run" if replay else ("analog" if self.sound.get_active() else "off")
        )
        command = [
            sys.executable,
            str(ROOT / "scripts/run-terminal.py"),
            "--run-label",
            "hdmi",
            "--speaker",
            speaker,
            "--seconds",
            str(32 if replay else self.args.seconds),
        ]
        if replay:
            command += [
                "--config",
                "artifacts/stress/region.json",
                "--replay-script",
                "artifacts/stress/sequence.txt",
            ]
        self.source.set_text(
            "位移回放   /   静音" if replay else "OV5647   /   实时采集"
        )
        self.state.set_text("启动中")
        self.info.set_text("正在连接本机 RTSP 服务")
        self.events.set_text("0")
        self.rate.set_text("—  /  —")
        for w in self.counts.values():
            w.set_text("0")
        self.duration = 29 if replay else self.args.seconds
        self.ready_at = None
        self.offset = 0
        self.frames = 0
        self.run = None
        self.player_started = False
        self.stopping = False
        self.controls(True)
        self.proc = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.DEVNULL)
        return False

    def play(self):
        self.player_started = True
        try:
            self.pipe = Gst.parse_launch(
                "rtspsrc location=rtsp://127.0.0.1:8554/live/camera protocols=tcp latency=90 ! rtph264depay ! h264parse ! mppvideodec format=BGRx ! queue max-size-buffers=2 leaky=downstream ! videorate drop-only=true ! video/x-raw,framerate=12/1 ! identity name=meter ! ximagesink name=screen sync=false"
            )
            self.pipe.get_by_name("meter").connect("handoff", self.on_frame)
            sink = self.pipe.get_by_name("screen")
            GstVideo.VideoOverlay.set_window_handle(
                sink, self.video.get_window().get_xid()
            )
            self.pipe.set_state(Gst.State.PLAYING)
        except (GLib.Error, TypeError, AttributeError) as exc:
            self.offline(str(exc))

    def on_frame(self, *_):
        self.frames += 1

    def offline(self, message):
        print("HDMI_ERROR", message, flush=True)
        self.info.set_text("本地显示异常，检查 GStreamer 日志")
        self.disconnect()

    def disconnect(self):
        if self.pipe:
            self.pipe.set_state(Gst.State.NULL)
            self.pipe = None
            self.video.queue_draw()

    def consume(self, line):
        d = fields(line)
        if line.startswith("READY ") and not self.player_started and not self.stopping:
            self.ready_at = time.monotonic()
            self.play()
        if line.startswith(("STATS ", "FINAL ")) and d.get("elapsed_ms"):
            t = d["elapsed_ms"] / 1000
            self.rate.set_text(f"{d['inferred'] / t:.1f} / {d['encoded'] / t:.1f}")
        if line.startswith("REGION "):
            self.state.set_text(
                "区域占用" if d["occupied"] else "确认中" if d["inside"] else "布防中"
            )
            self.events.set_text(str(d.get("events_saved", 0)))
        if line.startswith("ALARM_SAVED "):
            self.events.set_text(str(d["event"]))
        if line.startswith("POLICIES "):
            for m, w in self.counts.items():
                w.set_text(str(d.get("events_" + str(m), "—")))

    def tick(self):
        self.clock.set_text(time.strftime("%Y.%m.%d     %H:%M:%S"))
        if not self.proc:
            return True
        finished = self.proc.poll() is not None
        if not self.run:
            self.run = max(
                (ROOT / "artifacts").glob(f"hdmi-*-{self.proc.pid}"),
                key=lambda p: p.stat().st_mtime,
                default=None,
            )
        if self.run and (self.run / "pipeline.log").exists():
            with (self.run / "pipeline.log").open("rb") as f:
                f.seek(self.offset)
                for line in f:
                    if not line.endswith(b"\n"):
                        break
                    self.offset += len(line)
                    if not finished or not line.startswith(b"READY "):
                        self.consume(line.decode(errors="replace"))
        # Release the local hardware decoder before the finite RTSP source sends EOS.
        if (
            self.pipe
            and self.ready_at
            and time.monotonic() - self.ready_at >= self.duration - 0.8
        ):
            self.disconnect()
            self.info.set_text("正在汇总本轮数据")
        if self.pipe:
            message = self.pipe.get_bus().pop_filtered(Gst.MessageType.ERROR)
            if message:
                self.offline(str(message.parse_error()))
            elif self.frames:
                self.info.set_text(
                    f"HDMI   ·   MPP 硬解   /   720p     已送显 {self.frames} 帧     本地 RTSP :8554"
                )
        if finished:
            self.disconnect()
            status = self.proc.returncode
            self.proc = None
            print("HDMI_END", self.frames, "frames", status, flush=True)
            self.controls(False)
            self.state.set_text("已停止" if status == 0 else "启动或运行失败")
            self.info.set_text(
                "已停止采集   ·   右侧保留本轮结果"
                if status == 0
                else "请检查摄像头模式、端口与运行记录"
            )
            if self.args.exit_when_done or self.closing:
                Gtk.main_quit()
        return True

    def stop(self, *_):
        if self.proc and not self.stopping:
            self.stopping = True
            self.proc.terminate()
            self.buttons[2].set_sensitive(False)
            self.state.set_text("正在停止")
        self.disconnect()

    def quit(self, *_):
        self.closing = True
        self.stop()
        if not self.proc:
            Gtk.main_quit()
        return True


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--speaker", action="store_true")
    parser.add_argument("--start", choices=["demo", "camera"])
    parser.add_argument("--seconds", type=int, default=300)
    parser.add_argument("--exit-when-done", action="store_true")
    args = parser.parse_args()
    if args.seconds < 1:
        parser.error("seconds must be positive")
    console = Console(args)
    for sig in (signal.SIGTERM, signal.SIGINT):
        GLib.unix_signal_add(
            GLib.PRIORITY_DEFAULT, sig, lambda: console.quit() and False
        )
    Gtk.main()
