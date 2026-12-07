#!/usr/bin/env python3
"""Source-level WCAG text palette checks; no renderer or compiler is required."""
from pathlib import Path
import re
import unittest


UI = Path(__file__).resolve().parents[1] / "src/gui/ui"


def luminance(color):
    channels = [int(color[index:index + 2], 16) / 255 for index in (1, 3, 5)]
    linear = [value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4
              for value in channels]
    return sum(value * weight for value, weight in zip(linear, (0.2126, 0.7152, 0.0722)))


def contrast(foreground, background):
    light, dark = sorted((luminance(foreground), luminance(background)), reverse=True)
    return (light + 0.05) / (dark + 0.05)


class UiTextContrastTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        workbench = (UI / "workbench_controls.slint").read_text(encoding="utf-8")
        palette = workbench.split("export global WorkbenchStyle {", 1)[1].split("}", 1)[0]
        cls.colors = dict(re.findall(r"property <color> ([\w-]+): (#[0-9a-fA-F]{6});", palette))
        cls.network = (UI / "gallery_network_dialog.slint").read_text(encoding="utf-8")

    def assert_readable(self, foreground, background):
        ratio = contrast(foreground, background)
        self.assertGreaterEqual(ratio, 4.5,
                                f"{foreground} on {background}: {ratio:.3f}:1, expected >= 4.5:1")

    def test_wcag_reference_values(self):
        self.assertEqual(contrast("#000000", "#ffffff"), 21)
        self.assertEqual(contrast("#ffffff", "#ffffff"), 1)
        self.assertAlmostEqual(contrast("#777777", "#ffffff"), 4.478, places=3)

    def test_muted_text_on_workbench_surfaces(self):
        for surface in ("surface", "field-surface", "canvas"):
            with self.subTest(surface=surface):
                self.assert_readable(self.colors["muted-text"], self.colors[surface])

    def test_scoped_labels_use_text_token(self):
        for name in ("main_window.slint", "detail_popup.slint", "gallery_network_dialog.slint"):
            with self.subTest(file=name):
                source = (UI / name).read_text(encoding="utf-8")
                self.assertIn("WorkbenchStyle.muted-text", source)
                self.assertNotRegex(source, r"(?<![\w-])(?:color|text-color):[^;]*"
                                            r"WorkbenchStyle\.muted(?![\w-])")

    def test_network_row_text_palette(self):
        stripe = re.search(r"background: mod\(index, 2\) == 0 \? white : (#[0-9a-fA-F]{6});",
                           self.network).group(1)
        declarations = sorted(set(re.findall(r"(?<![\w-])(?:color|text-color):\s*([^;]+);", self.network)))
        self.assertTrue(declarations)
        for expression in declarations:
            colors = re.findall(r"#[0-9a-fA-F]{6}\b", expression)
            colors += [self.colors[name] for name in re.findall(r"WorkbenchStyle\.([\w-]+)", expression)]
            self.assertTrue(colors, f"Unresolved text color: {expression}")
            for foreground in colors:
                for background in ("#ffffff", stripe):
                    with self.subTest(foreground=foreground, background=background):
                        self.assert_readable(foreground, background)

    def test_network_secondary_text_on_header_and_unknown_badge(self):
        header = re.search(r"heading: true; background: (#[0-9a-fA-F]{6});", self.network).group(1)
        badge = re.search(r"background: !root.device.encryption-known \? (#[0-9a-fA-F]{6})",
                          self.network).group(1)
        for background in (header, badge):
            with self.subTest(background=background):
                self.assert_readable(self.colors["muted-text"], background)


if __name__ == "__main__":
    unittest.main()
