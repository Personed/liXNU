# SPDX-License-Identifier: GPL-2.0-only
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[2] / "tools" / "hosted" / "fb2png.py"


class FramebufferConversionTests(unittest.TestCase):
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
