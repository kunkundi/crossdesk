"""Exercise remote wheel conversion with the production Swift mouse input."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires the Apple Swift runtime")
class MouseWheelTest(unittest.TestCase):
    def test_wheel_direction_and_other_scroll_sources(self):
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/Input/RemoteMouseInput.swift"
        with tempfile.TemporaryDirectory(prefix="crossdesk-wheel-tests-") as directory:
            harness = Path(directory) / "Tests.swift"
            harness.write_text(r'''
import Foundation
import CoreGraphics

// The UIKit surface is absent in this host-side test.
final class RemoteTouchSurface {
    var fixedPointerTarget: CGPoint? { nil }
    var fixedMousePointer: Bool { false }
    func panFromFixedPointer(_ delta: CGSize) {}
    func cancelInput() {}
}

@main enum MouseWheelTests {
    @MainActor static func main() {
        for inverted in [false, true] {
            for (distance, ticks) in [(0, 0), (1, 1), (-1, -1), (36, 3), (-27, -2)] {
                let wheel = PhysicalScrollDelta(translation: CGPoint(x: 25, y: distance),
                                                discrete: true, invertMouseWheel: inverted)
                precondition(wheel.dy == (inverted ? -ticks : ticks))
                precondition(wheel.dx == -2 && wheel.remainder == .zero)
            }

            let pad = PhysicalScrollDelta(translation: CGPoint(x: -27, y: 17),
                                          discrete: false, invertMouseWheel: inverted)
            precondition(pad.dx == 2 && pad.dy == 1 && pad.remainder == CGPoint(x: -3, y: 5))
            let small = PhysicalScrollDelta(translation: pad.remainder,
                                            discrete: false, invertMouseWheel: inverted)
            precondition(small.dx == 0 && small.dy == 0 && small.remainder == pad.remainder)
        }

        let mouse = RemoteMouseInput()
        var ticks: [Int] = []
        mouse.send = { _, _, flag, wheel in if flag == 7 { ticks.append(wheel) } }
        mouse.scroll(1)
        mouse.scroll(-1)
        precondition(ticks == [1, -1])
    }
}
''')
            binary = Path(directory) / "wheel-tests"
            subprocess.run(["xcrun", "swiftc", str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
