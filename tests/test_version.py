import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from stamp import reserve


class Version(unittest.TestCase):
    def test_series(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "VERSION").write_text("2.1.1")
            self.assertEqual(reserve(root), "2.1.1")
            self.assertEqual(reserve(root), "2.1.2")
            (root / "VERSION").write_text("2.2.1")
            self.assertEqual(reserve(root), "2.2.1")
