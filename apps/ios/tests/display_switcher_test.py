"""Exercise the iOS edge switcher's swipe and placement logic with real SwiftUI types."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires SwiftUI")
class DisplaySwitcherTest(unittest.TestCase):
    def test_swipes_and_docking(self):
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/RemoteDisplaySwitcher.swift"
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            harness = root / "SwitcherTests.swift"
            harness.write_text(r'''
import SwiftUI

@main
@MainActor
enum SwitcherTests {
    static func main() {
        func swipe(_ selected: Int, _ count: Int, _ x: CGFloat, _ y: CGFloat) -> Int? {
            RemoteDisplaySwitcher.swipeTarget(from: selected, count: count,
                                              translation: CGSize(width: x, height: y))
        }
        precondition(swipe(1, 3, 5, -40) == 2)
        precondition(swipe(1, 3, 0, 200) == 0)
        precondition(swipe(0, 3, 0, 50) == nil && swipe(2, 3, 0, -50) == nil)
        precondition(swipe(1, 3, 0, 8) == nil && swipe(1, 3, 60, -40) == nil)
        precondition(swipe(0, 0, 0, -40) == nil && swipe(2, 1, 0, 40) == nil)

        let size = CGSize(width: 390, height: 600)
        for direction: LayoutDirection in [.leftToRight, .rightToLeft] {
          for onLeft in [true, false] {
            let physicalX: CGFloat = onLeft ? 22 : size.width - 22
            let x = direction == .leftToRight ? physicalX : size.width - physicalX
            for collapsed in [true, false] {
                func center(_ orb: CGPoint, mouse: CGRect? = nil) -> CGPoint {
                    RemoteDisplaySwitcher.center(in: size, onLeft: onLeft, direction: direction,
                                                 collapsed: collapsed, orbCenter: orb, orbRadius: 27,
                                                 mouseFrame: mouse)
                }
                precondition(center(CGPoint(x: x, y: 44)) == CGPoint(x: x, y: 300))
                precondition(center(CGPoint(x: size.width - x, y: 300)).y == 300)
                let halfHeight: CGFloat = collapsed ? 22 : 30
                for orbY: CGFloat in [295, 300, 315] {
                    let y = center(CGPoint(x: x, y: orbY)).y
                    precondition(abs(y - orbY) >= halfHeight + 27)
                    precondition(y >= halfHeight && y <= size.height - halfHeight)
                }
                let mouse = CGRect(x: physicalX - 70, y: 266, width: 140, height: 68)
                let orb = CGPoint(x: x, y: 238)
                let tabY = center(orb, mouse: mouse).y
                precondition(tabY - halfHeight >= mouse.maxY || tabY + halfHeight <= mouse.minY)
                precondition(abs(tabY - orb.y) >= halfHeight + 27)
                let otherEdge = mouse.offsetBy(dx: size.width - 2 * physicalX, dy: 0)
                precondition(center(CGPoint(x: x, y: 44), mouse: otherEdge).y == 300)
            }
          }
        }
    }
}
''', encoding="utf-8")
            binary = root / "switcher-tests"
            subprocess.run(["xcrun", "swiftc", str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)
