import sys
import tempfile
import unittest
import wave
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from speaker import Speaker


class Audio(unittest.TestCase):
    def run_case(self, mock, mode, source):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / "events").mkdir()
            (root / "events/events.jsonl").write_text('{"source":"' + source + '"}\n')
            speaker = Speaker(root, mode)
            speaker.start()
            stats = speaker.stop()
            self.assertFalse(stats["worker_alive"])
            if mode != "off" and stats.get("cue") == "tone":
                with wave.open(str(root / "alert.wav")) as audio:
                    self.assertEqual(audio.getnframes(), 11025)
            return stats

    @patch("speaker.subprocess.run")
    def test_notification(self, mock):
        self.assertEqual(self.run_case(mock, "off", "camera")["requests"], 0)
        self.assertEqual(self.run_case(mock, "analog", "replay")["requests"], 0)
        self.assertEqual(self.run_case(mock, "dry-run", "replay")["requests"], 1)
        mock.assert_not_called()
        mock.side_effect = FileNotFoundError("no audio device")
        self.assertEqual(self.run_case(mock, "analog", "camera")["failed"], 1)
        self.assertIn("--device=AudioCodec-Playback", mock.call_args.args[0])
