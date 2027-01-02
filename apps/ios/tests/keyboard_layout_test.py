"""Run the session keyboard sizing and viewport code with the Apple Swift runtime."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires the Apple Swift runtime")
class KeyboardLayoutTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="crossdesk-keyboard-layout-")
        cls.addClassCleanup(cls.temp.cleanup)
        root = Path(cls.temp.name)
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/Input/RemoteKeyboardLayout.swift"
        harness = root / "main.swift"
        harness.write_text(r'''
import CoreGraphics

let landscape = CGSize(width: 1200, height: 900)
let video = CGRect(x: 0, y: 112.5, width: 1200, height: 675)
let bottomField = CGPoint(x: 0.5, y: 0.9)
let panel = CGRect(x: 0, y: 600, width: 1200, height: 300)

func height(_ size: CGSize, _ native: CGFloat, pad: Bool = true) -> CGFloat {
    RemoteKeyboardMetrics.panelSize(in: size, bottomInset: 20, isPad: pad,
        nativeHeight: native).height
}

func lift(_ state: KeyboardViewport, _ frames: [CGRect], atFit: Bool = true,
          followsInput: Bool = true) -> CGFloat {
    state.lift(video: video, surfaceSize: landscape, coveredFrames: frames,
               atFit: atFit, followsInput: followsInput)
}

switch CommandLine.arguments[1] {
case "height":
    // The cache may contain a fallback, a small accessory row or a tall IME.
    for native: CGFloat in [0, 64, 225, 364, 526, 64] {
        precondition(height(landscape, native) == 300)
        precondition(height(CGSize(width: 820, height: 1180), native) == 300)
        precondition(height(CGSize(width: 819, height: 1180), native) == 382)
        precondition(height(CGSize(width: 900, height: 250), native) == 250)
    }
    precondition(height(landscape, 225, pad: false) == 225)
case "switch":
    let floating = CGRect(x: 850, y: 500, width: 300, height: 320)
    let docked = CGRect(x: 0, y: 440, width: 1200, height: 460)
    var state = KeyboardViewport.followInput(CGPoint(x: 0.5, y: 0.2))
    precondition(lift(state, [panel]) == 0)
    state.updateInputForSwitch(bottomField)
    // The new target is at y=720. Keep 32 points between it and each panel.
    for _ in 0..<3 {
        precondition(lift(state, [floating]) == 0)
        precondition(lift(state, [floating.offsetBy(dx: -400, dy: 0)]) == 252)
        precondition(lift(state, [panel]) == 152)
        precondition(lift(state, [docked]) == 312)
        precondition(lift(state, [panel]) == 152)
        precondition(lift(state, []) == 0)
    }
case "policy":
    for mode in [RemoteKeyboardMode.system, .computer] {
        precondition(mode.followsInput(isPad: true, fixedPicture: true, nativeTouch: true))
        precondition(mode.followsInput(isPad: true, fixedPicture: false, nativeTouch: false))
        precondition(!mode.followsInput(isPad: true, fixedPicture: true, nativeTouch: false))
    }
    precondition(!RemoteKeyboardMode.computer.followsInput(isPad: false, fixedPicture: true, nativeTouch: true))
    precondition(!RemoteKeyboardMode.shortcuts.followsInput(isPad: true, fixedPicture: true, nativeTouch: true))
    precondition(lift(.followInput(bottomField), [panel], followsInput: false) == 0)
case "viewport":
    var held = KeyboardViewport.holdLift(75)
    var panned = KeyboardViewport.panAtFit(hiddenVideoFraction: 0.2)
    var manual = KeyboardViewport.keepViewport
    held.updateInputForSwitch(bottomField)
    panned.updateInputForSwitch(bottomField)
    manual.updateInputForSwitch(bottomField)
    precondition(lift(held, [panel]) == 75)
    precondition(lift(panned, [panel]) == 84.5)
    precondition(lift(manual, [panel]) == 0)
    precondition(lift(.followInput(nil), [panel], atFit: false) == 0)
    precondition(lift(.followInput(nil), [panel]) == 219.5)
    let portrait = CGSize(width: 900, height: 1200)
    let desktop = CGRect(x: 0, y: 300, width: 900, height: 600)
    let keyboard = CGRect(x: 0, y: 800, width: 900, height: 400)
    let offset = KeyboardViewport.followInput(nil).lift(video: desktop, surfaceSize: portrait,
        coveredFrames: [keyboard], atFit: true, followsInput: true)
    precondition(desktop.maxY - offset == keyboard.minY - 32 && desktop.minY - offset >= 0)
default:
    fatalError("Unknown test")
}
''')
        cls.binary = root / "keyboard-layout-tests"
        subprocess.run(["xcrun", "swiftc", str(source), str(harness), "-o", str(cls.binary)], check=True)

    def test_panel_height_is_independent_of_docking_history(self):
        subprocess.run([self.binary, "height"], check=True)

    def test_switch_uses_current_field_and_obstruction(self):
        subprocess.run([self.binary, "switch"], check=True)

    def test_fixed_picture_and_native_touch(self):
        subprocess.run([self.binary, "policy"], check=True)

    def test_user_pan_zoom_and_fitted_desktop(self):
        subprocess.run([self.binary, "viewport"], check=True)


if __name__ == "__main__":
    unittest.main()
