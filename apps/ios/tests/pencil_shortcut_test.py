"""Exercise the production Apple Pencil shortcut settings with the Apple Swift runtime."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires the Apple Swift runtime")
class PencilShortcutTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="crossdesk-pencil-shortcut-tests-")
        cls.addClassCleanup(cls.temp.cleanup)
        root = Path(cls.temp.name)
        harness = root / "PencilShortcutTests.swift"
        harness.write_text(r'''
import Foundation

func expect(_ condition: @autoclosure () -> Bool, _ message: String) {
    if !condition() { fatalError(message) }
}

@main
enum PencilShortcutTests {
    static func main() {
        let test = CommandLine.arguments[1]
        let suite = "crossdesk.pencil-shortcut-tests.\(ProcessInfo.processInfo.processIdentifier)"
        let defaults = UserDefaults(suiteName: suite)!
        defaults.removePersistentDomain(forName: suite)
        defer { defaults.removePersistentDomain(forName: suite) }

        if test == "defaults" {
            expect(PencilShortcut.saved(for: .doubleTap, defaults: defaults) == .undo,
                   "Double tap defaults to undo")
            expect(PencilShortcut.saved(for: .squeeze, defaults: defaults) == .none,
                   "Squeeze defaults to no action")
        } else if test == "keys" {
            expect(PencilShortcut.Gesture.doubleTap.defaultsKey == "crossdesk.mobile.pencil-double-tap",
                   "The saved double-tap key keeps its original name")
            expect(PencilShortcut.Gesture.squeeze.defaultsKey != PencilShortcut.Gesture.doubleTap.defaultsKey,
                   "Each gesture has its own key")
            // A value saved by an earlier version is still read.
            defaults.set("89,17", forKey: "crossdesk.mobile.pencil-double-tap")
            expect(PencilShortcut.saved(for: .doubleTap, defaults: defaults) == .redo,
                   "An existing double-tap choice survives")
            expect(PencilShortcut.saved(for: .squeeze, defaults: defaults) == .none,
                   "An existing double-tap choice does not leak into squeeze")
        } else if test == "independent" {
            let chord = PencilShortcut(key: 66, modifiers: [17, 16])
            chord.save(for: .squeeze, defaults: defaults)
            expect(PencilShortcut.saved(for: .squeeze, defaults: defaults) == chord,
                   "Squeeze keeps a custom chord")
            expect(PencilShortcut.saved(for: .doubleTap, defaults: defaults) == .undo,
                   "Saving squeeze leaves double tap untouched")
            PencilShortcut.none.save(for: .doubleTap, defaults: defaults)
            expect(PencilShortcut.saved(for: .doubleTap, defaults: defaults) == .none,
                   "Double tap can be turned off")
            expect(PencilShortcut.saved(for: .squeeze, defaults: defaults) == chord,
                   "Saving double tap leaves squeeze untouched")
        } else if test == "invalid" {
            defaults.set("999,17", forKey: PencilShortcut.Gesture.doubleTap.defaultsKey)
            defaults.set("66,91", forKey: PencilShortcut.Gesture.squeeze.defaultsKey)
            expect(PencilShortcut.saved(for: .doubleTap, defaults: defaults) == .undo,
                   "An invalid double-tap value falls back to its default")
            expect(PencilShortcut.saved(for: .squeeze, defaults: defaults) == .none,
                   "An invalid squeeze value falls back to its default")
        } else {
            fatalError("Unknown test")
        }
    }
}
''')
        sources = Path(__file__).resolve().parents[1] / "CrossDeskMobile/Input"
        cls.binary = root / "pencil-shortcut-tests"
        subprocess.run(["xcrun", "swiftc", str(sources / "PencilShortcut.swift"),
                        str(sources / "RemoteShortcuts.swift"), str(harness),
                        "-o", str(cls.binary)],
                       check=True, capture_output=True, text=True)

    def test_defaults(self):
        self.run_case("defaults")

    def test_existing_double_tap_key(self):
        self.run_case("keys")

    def test_gestures_saved_independently(self):
        self.run_case("independent")

    def test_invalid_values_fall_back(self):
        self.run_case("invalid")

    def run_case(self, name):
        subprocess.run([str(self.binary), name], check=True, capture_output=True, text=True)


if __name__ == "__main__":
    unittest.main()
