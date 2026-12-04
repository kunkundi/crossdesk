"""Exercise the fractional wheel input used by the iOS session."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires Swift and Combine")
class PointerScrollTest(unittest.TestCase):
    def test_fractional_samples_preserve_both_axes(self):
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile" / "Input" / "RemoteMouseInput.swift"
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            main = folder / "main.swift"
            main.write_text(r'''
import Foundation

var scroll = RemoteScrollAccumulator()
func expect(_ delta: CGPoint, x: Int, y: Int) {
    let steps = scroll.consume(delta)
    precondition(steps.x == x && steps.y == y, "Unexpected wheel steps: \(steps)")
}

expect(CGPoint(x: 0.75, y: -0.25), x: 0, y: 0)
expect(CGPoint(x: 0.5, y: -0.25), x: 1, y: 0)
expect(CGPoint(x: -CGFloat.infinity, y: 1), x: 0, y: 0)
expect(CGPoint(x: -1.5, y: -0.75), x: -1, y: -1)
expect(CGPoint(x: -0.75, y: 0.25), x: -1, y: 0)
expect(CGPoint(x: 1000, y: -1000), x: 120, y: -120)
expect(.zero, x: 0, y: 0)
''', encoding="utf-8")
            binary = folder / "pointer-scroll-test"
            subprocess.run(["swiftc", str(source), str(main), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)
