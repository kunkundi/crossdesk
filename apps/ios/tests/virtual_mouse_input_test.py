from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires the Apple Swift runtime")
class VirtualMouseInputTest(unittest.TestCase):
    def test_layout_changes_before_and_after_pointer_input(self):
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/Input/RemoteMouseInput.swift"
        with tempfile.TemporaryDirectory() as directory:
            harness = Path(directory) / "main.swift"
            harness.write_text(r'''
import Foundation
import CoreGraphics

let initial = CGPoint(x: 0.89, y: 0.84)
let fullscreen = CGPoint(x: 0.86, y: 0.82)
let mouse = RemoteMouseInput()
mouse.viewportSize = CGSize(width: 1000, height: 600)
var events: [Int] = []
mouse.send = { _, _, action, _ in events.append(action) }
mouse.updateDefaultVirtualPointer(initial, followsGeometry: true)
mouse.releaseAll()  // The controls release input during a window resize.
mouse.updateDefaultVirtualPointer(fullscreen, followsGeometry: true)
precondition(mouse.virtualPointer == fullscreen && events.isEmpty)

mouse.setVirtualButton(left: true, down: true)
mouse.updateDefaultVirtualPointer(initial, followsGeometry: true)
precondition(mouse.virtualPointer == fullscreen && mouse.x == Float(fullscreen.x))
mouse.moveVirtualPointer(by: CGSize(width: 1000, height: 0))
mouse.setVirtualButton(left: true, down: false)
mouse.updateDefaultVirtualPointer(initial, followsGeometry: true)
precondition(mouse.virtualPointer == CGPoint(x: 1, y: fullscreen.y))
precondition(events == [1, 0, 2])

let phone = RemoteMouseInput()
phone.updateDefaultVirtualPointer(initial, followsGeometry: false)
phone.updateDefaultVirtualPointer(fullscreen, followsGeometry: true)
precondition(phone.virtualPointer == initial)
''')
            binary = Path(directory) / "virtual-mouse-test"
            subprocess.run(["xcrun", "swiftc", str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
