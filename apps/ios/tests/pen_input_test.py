"""Exercise the production Apple Pencil state with the Apple Swift runtime."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires the Apple Swift runtime")
class PenInputTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="crossdesk-pen-input-tests-")
        cls.addClassCleanup(cls.temp.cleanup)
        root = Path(cls.temp.name)
        bridge = Path(__file__).resolve().parents[1] / "CrossDeskMobile/Bridge/CrossDeskRTCBridge.h"
        text = bridge.read_text()
        # Only the plain C pen declarations are needed; the bridge class itself
        # depends on iOS frameworks.
        start = text.index("/// Native pen state flags")
        end = text.index("typedef NS_ENUM(NSInteger, CrossDeskVideoAdaptationPolicy)")
        header = root / "Pen.h"
        header.write_text("#import <Foundation/Foundation.h>\n" + text[start:end])
        harness = root / "PenInputTests.swift"
        harness.write_text(r'''
import Foundation

func expect(_ condition: @autoclosure () -> Bool, _ message: String) {
    if !condition() { fatalError(message) }
}

func sample(_ x: Float, _ flags: CrossDeskPenFlags, roll: Float = -1) -> CrossDeskPenSample {
    CrossDeskPenSample(x: x, y: 0.5, pressure: 0.5, altitude: 1, azimuth: 0,
                       hoverDistance: 0, timeMicros: 1, flags: flags.rawValue, roll: roll)
}

@main
enum PenInputTests {
    static func main() {
        let test = CommandLine.arguments[1]
        let mouse = RemoteMouseInput()
        let pen = mouse.pen
        var sent: [[CrossDeskPenSample]] = []
        pen.send = { sent.append($0) }
        let contact: CrossDeskPenFlags = [.inRange, .inContact]

        if test == "stroke" {
            expect(!pen.suppressesFingers, "Fingers work before the pen is used")
            pen.update([sample(0.1, contact), sample(0.2, contact)])
            expect(sent.count == 1 && sent[0].count == 2, "A batch is sent as one message")
            expect(pen.inContact && pen.suppressesFingers, "Contact rejects palms")
            pen.update([sample(0.3, [])])
            expect(!pen.inRange && pen.suppressesFingers,
                   "Fingers stay rejected right after lifting")
            Thread.sleep(forTimeInterval: RemotePenInput.palmRejectionInterval + 0.05)
            expect(!pen.suppressesFingers, "Fingers return after the grace period")
        } else if test == "overflow" {
            pen.update((0..<40).map { sample(Float($0) / 40, contact) })
            expect(sent.count == 2 && sent[0].count == 32 && sent[1].count == 8 &&
                   sent[0][0].x == 0 && sent[1][7].x == Float(39) / 40,
                   "Oversized batches are split in order without losing samples")
        } else if test == "cancel" {
            pen.update([sample(0.4, contact)])
            mouse.releaseAll()
            let last = sent.last!.last!
            expect(last.flags == CrossDeskPenFlags.canceled.rawValue && last.x == 0.4,
                   "Releasing mouse input cancels an active stroke in place")
            expect(!pen.inRange, "Cancel clears the pen state")
            sent.removeAll()
            mouse.releaseAll()
            expect(sent.isEmpty, "An idle pen sends nothing on release")
        } else if test == "keepalive" {
            pen.update([sample(0.5, contact)])
            RunLoop.main.run(until: Date().addingTimeInterval(0.35))
            expect(sent.count >= 3, "A pen held still is refreshed for the host")
            expect(sent.dropFirst().allSatisfy { $0.count == 1 && $0[0].flags == contact.rawValue },
                   "Refreshes repeat the current contact")
            pen.update([sample(0.5, [])])
            let count = sent.count
            RunLoop.main.run(until: Date().addingTimeInterval(0.25))
            expect(sent.count == count, "Refreshes stop after the pen lifts")
        } else if test == "hover-lift" {
            // Hover-capable iPads lift into range without contact.
            pen.update([sample(0.6, contact, roll: 1.25), sample(0.6, .inRange, roll: 1.25)])
            expect(pen.inRange && !pen.inContact && pen.suppressesFingers,
                   "A lifted pen above the screen stays in range")
            expect(pen.lastSample?.roll == 1.25, "The lifted state keeps the barrel roll")
            RunLoop.main.run(until: Date().addingTimeInterval(0.35))
            expect(sent.count >= 3 && sent.dropFirst().allSatisfy {
                       $0.count == 1 && $0[0].flags == CrossDeskPenFlags.inRange.rawValue &&
                       $0[0].roll == 1.25 },
                   "Hover is refreshed for the host like contact")
            pen.update([sample(0.6, [])])
            expect(!pen.inRange && pen.lastSample == nil, "Leaving range clears the state")
        } else {
            fatalError("Unknown test")
        }
    }
}
''')
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/Input/RemoteMouseInput.swift"
        cls.binary = root / "pen-input-tests"
        subprocess.run(["xcrun", "swiftc", "-import-objc-header", str(header), str(source),
                        str(harness), "-o", str(cls.binary)],
                       check=True, capture_output=True, text=True)

    def test_stroke_and_palm_rejection(self):
        self.run_case("stroke")

    def test_batch_split(self):
        self.run_case("overflow")

    def test_release_cancels(self):
        self.run_case("cancel")

    def test_keepalive(self):
        self.run_case("keepalive")

    def test_hover_lift_keeps_range(self):
        self.run_case("hover-lift")

    def run_case(self, name):
        subprocess.run([str(self.binary), name], check=True, capture_output=True, text=True)


if __name__ == "__main__":
    unittest.main()
