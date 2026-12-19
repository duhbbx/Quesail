import importlib.util
import struct
import unittest
import zlib

import pathlib

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "check-visual-regression.py"
SPEC = importlib.util.spec_from_file_location("check_visual_regression", SCRIPT)
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


def make_png(width: int, height: int, rgb: tuple[int, int, int], flt: int = 0) -> bytes:
    def chunk(ctype: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", zlib.crc32(ctype + data) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    raw = bytearray()
    row = bytes(rgb) * width
    for y in range(height):
        raw.append(flt)
        if flt == 0:
            raw.extend(row)
        elif flt == 1:
            raw.extend(row[:3] + bytes([0]) * ((width - 1) * 3))
        elif flt == 2:
            raw.extend(row if y == 0 else bytes([0]) * len(row))
        else:
            raw.extend(row)
    return MOD.PNG_SIGNATURE + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw))) + chunk(b"IEND", b"")


class VisualRegressionTest(unittest.TestCase):
    def test_decodes_png_filters_and_checks_polarity(self):
        for flt in (0, 1, 2):
            png = make_png(4, 4, (240, 240, 245), flt=flt)
            w, h, rgb = MOD.decode_png_rgb(png)
            self.assertEqual((w, h), (4, 4))
            self.assertAlmostEqual(MOD.mean_luminance(rgb), 240.36, delta=0.5)
            self.assertIsNone(MOD.check_theme_polarity("light", MOD.mean_luminance(rgb)))

        _, _, dark_rgb = MOD.decode_png_rgb(make_png(4, 4, (24, 28, 36)))
        self.assertIsNone(MOD.check_theme_polarity("dark", MOD.mean_luminance(dark_rgb)))
        self.assertIsNotNone(MOD.check_theme_polarity("dark", 200.0))

    def test_compares_identical_and_drifted_images(self):
        _, _, a = MOD.decode_png_rgb(make_png(4, 4, (200, 200, 200)))
        _, _, b = MOD.decode_png_rgb(make_png(4, 4, (200, 200, 200)))
        _, _, c = MOD.decode_png_rgb(make_png(4, 4, (30, 30, 30)))
        self.assertEqual(MOD.compare_rgb(a, b)["changed_pct"], 0.0)
        self.assertEqual(MOD.compare_rgb(a, c)["changed_pct"], 100.0)


if __name__ == "__main__":
    unittest.main()
