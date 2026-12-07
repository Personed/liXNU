# SPDX-License-Identifier: GPL-2.0-only
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[2] / "tools" / "hosted" / "fb2png.py"


class FramebufferConversionTests(unittest.TestCase):
    def test_accepts_output_filenames_starting_with_a_hyphen(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "framebuffer"
            source.write_bytes(b"\x11\x22\x33\xff")
            for name in ("-capture.png", "-h"):
                with self.subTest(name=name):
                    result = subprocess.run(
                        [sys.executable, str(SCRIPT), str(source), "1", "1", name],
                        cwd=directory,
                        capture_output=True,
                        text=True,
                        timeout=3,
                    )
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertTrue((Path(directory) / name).read_bytes().startswith(b"\x89PNG\r\n\x1a\n"))

    def test_rejects_nonpositive_dimensions_without_writing_a_png(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "framebuffer"
            output = Path(directory) / "frame.png"
            source.write_bytes(b"")
            for width, height in ((0, 1), (1, 0), (-1, 1)):
                with self.subTest(width=width, height=height):
                    result = subprocess.run(
                        [sys.executable, str(SCRIPT), str(source), str(width), str(height), str(output)],
                        capture_output=True,
                        text=True,
                        timeout=3,
                    )
                    self.assertEqual(result.returncode, 2, result.stderr)
                    self.assertIn("width and height must be positive", result.stderr)
                    self.assertFalse(output.exists())
