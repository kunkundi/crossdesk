"""Exercise the production Apple Pencil notice timing with the Apple Swift runtime."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires the Apple Swift runtime")
class PencilActivityNoticeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="crossdesk-pencil-notice-tests-")
        cls.addClassCleanup(cls.temp.cleanup)
        root = Path(cls.temp.name)
        harness = root / "PencilActivityNoticeTests.swift"
        harness.write_text(r'''
import Foundation

func expect(_ condition: @autoclosure () -> Bool, _ message: String) {
    if !condition() { fatalError(message) }
}

@main
enum PencilActivityNoticeTests {
    static func main() {
        let idle = PencilActivityNotice.idleInterval
        var notice = PencilActivityNotice()
        switch CommandLine.arguments[1] {
        case "first":
            expect(idle == 300, "The idle period is five minutes")
            expect(notice.activity(at: 1000, nativePenActive: true),
                   "The first pencil activity shows the notice")
        case "repeat":
            _ = notice.activity(at: 1000, nativePenActive: true)
            expect(!notice.activity(at: 1000.1, nativePenActive: true), "Continued use stays quiet")
            // Use keeps refreshing the idle timer, so a long session never
            // counts as idle.
            expect(!notice.activity(at: 1000 + idle - 1, nativePenActive: true),
                   "Use within five minutes stays quiet")
            expect(!notice.activity(at: 1000 + 2 * idle - 2, nativePenActive: true),
                   "Use within five minutes of the last use stays quiet")
        case "idle":
            _ = notice.activity(at: 1000, nativePenActive: true)
            expect(notice.activity(at: 1000 + idle, nativePenActive: true),
                   "Use after five idle minutes shows the notice again")
            expect(!notice.activity(at: 1000 + idle + 1, nativePenActive: true),
                   "It shows only once after the idle period")
        case "reset":
            _ = notice.activity(at: 1000, nativePenActive: true)
            notice.reset()
            expect(notice.activity(at: 1001, nativePenActive: true),
                   "A new connection shows the notice again")
        case "inactive":
            expect(!notice.activity(at: 1000, nativePenActive: false),
                   "Nothing is shown without native pen input")
            expect(!notice.activity(at: 1001, nativePenActive: false),
                   "Nothing is shown without native pen input")
            expect(notice.activity(at: 1002, nativePenActive: true),
                   "Activity without native pen input does not use up the notice")
        default:
            fatalError("Unknown test")
        }
    }
}
''')
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/Input/PencilActivityNotice.swift"
        cls.binary = root / "pencil-activity-notice-tests"
        subprocess.run(["xcrun", "swiftc", str(source), str(harness), "-o", str(cls.binary)],
                       check=True, capture_output=True, text=True)

    def test_first_activity_shows(self):
        self.run_case("first")

    def test_no_repeat_within_idle_period(self):
        self.run_case("repeat")

    def test_shows_again_after_idle_period(self):
        self.run_case("idle")

    def test_reset_shows_again(self):
        self.run_case("reset")

    def test_hidden_without_native_pen(self):
        self.run_case("inactive")

    def run_case(self, name):
        subprocess.run([str(self.binary), name], check=True, capture_output=True, text=True)


if __name__ == "__main__":
    unittest.main()
