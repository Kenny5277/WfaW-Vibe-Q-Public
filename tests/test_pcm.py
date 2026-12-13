import subprocess
import sys
import tempfile
import unittest
import wave
from pathlib import Path

from tools.compare_pcm import compare


class RenderComparison(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.a = Path(directory.name) / "dry.wav"
        self.b = Path(directory.name) / "insert.wav"

    def write(self, path, payload, channels=2, width=3, rate=48000):
        with wave.open(str(path), "wb") as stream:
            stream.setparams((channels, width, rate, 0, "NONE", "not compressed"))
            stream.writeframes(payload)

    def test_identical_stereo_24bit(self):
        payload = bytes(range(252)) * 400
        self.write(self.a, payload)
        self.write(self.b, payload)
        self.assertIsNone(compare(self.a, self.b))

    def test_changed_sample_across_chunk_boundary(self):
        payload = bytearray(8194 * 6)
        self.write(self.a, payload)
        payload[8192 * 6 + 5] = 1
        self.write(self.b, payload)
        self.assertEqual(compare(self.a, self.b), "First differing sample at frame 8192, channel 2")

    def test_format_and_length_mismatch(self):
        self.write(self.a, bytes(12))
        for options, size in [({"channels": 1}, 12), ({"width": 2}, 12),
                              ({"rate": 44100}, 12), ({}, 18)]:
            with self.subTest(options=options, size=size):
                self.write(self.b, bytes(size), **options)
                self.assertIn("Format or length differs", compare(self.a, self.b))

    def test_identically_truncated_files(self):
        self.write(self.a, bytes(12))
        partial = self.a.read_bytes()[:-6]
        self.a.write_bytes(partial)
        self.b.write_bytes(partial)
        with self.assertRaisesRegex(ValueError, "Truncated"):
            compare(self.a, self.b)

    def test_cli_rejects_empty_render(self):
        self.write(self.a, b"")
        result = subprocess.run([sys.executable, "tools/compare_pcm.py", self.a, self.a],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("Empty render", result.stderr)
