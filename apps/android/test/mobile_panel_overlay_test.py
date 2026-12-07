#!/usr/bin/env python3
"""Source contracts for panel-only suppression; not a native UI interaction test."""
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[3]


class MobilePanelOverlayTest(unittest.TestCase):
    maxDiff = 1000

    def assert_contains(self, needle, source):
        self.assertTrue(needle in source, f"Missing source contract: {needle}")

    def test_android_hides_without_detaching_mouse_geometry(self):
        source = (ROOT / "apps/android/app/src/main/java/cn/crossdesk/mobile/SessionControls.java").read_text(encoding="utf-8")
        position = source.split("private void positionMouse(){", 1)[1].split("void setMuted", 1)[0]
        self.assert_contains("VirtualMousePreference.shown(mouseVisible, gameActive, pictureInPicture, waiting.getVisibility() != GONE)", position)
        self.assert_contains("mouseBar.setVisibility(menu == null ? VISIBLE : INVISIBLE);", position)
        # Only the existing eligibility guard detaches geometry. Opening a panel
        # must not unpan the picture or change the saved visibility preference.
        self.assertEqual(position.count("gameVideo.positionMouseBar(null, 0, 0);"), 1)
        self.assertNotIn("menu == null &&", position)
        opening = source.split("private void openMenu(String page){", 1)[1].split("private void renderPrivacy", 1)[0]
        self.assertLess(opening.index("cancelMouseInput();"), opening.index("positionMouse();"))
        self.assert_contains("closeMenu(false);", opening)
        closing = source.split("private void closeMenu(boolean restoreMouse)", 1)[1].split("private void openMenu", 1)[0]
        self.assert_contains("if(restoreMouse)positionMouse();", closing)
        self.assert_contains("private void closeMenu(){closeMenu(true);}", source)
        self.assertNotIn("mouseVisible=", opening + closing)
        self.assertNotIn("mouseBar.isShown()", opening)

    def test_ios_suppresses_rendering_not_layout(self):
        source = (ROOT / "apps/ios/CrossDeskMobile/RemoteSessionView.swift").read_text(encoding="utf-8")
        controls = source.split("private func floatingStatusControls(", 1)[1].split("private var orbCanIdle", 1)[0]
        self.assert_contains("if !statusMenuVisible, let mouseLayout {", controls)
        layout = source.split("private var virtualMouseLayout:", 1)[1].split("private var dockedKeyboard", 1)[0]
        self.assertNotIn("statusMenuVisible", layout)
        toggle = source.split("private func toggleStatusMenu()", 1)[1].split("private func orbGesture", 1)[0]
        self.assertLess(toggle.index("mouseInput.releaseAll()"), toggle.index("statusMenuVisible.toggle()"))

    def test_harmony_suppresses_rendering_not_pointer_geometry(self):
        source = (ROOT / "apps/harmony/entry/src/main/ets/mobile/MobileRemoteView.ets").read_text(encoding="utf-8")
        self.assert_contains("if (!this.menu && this.showMouseBar()) { this.MouseBar() }", source)
        eligibility = source.split("private showMouseBar(): boolean", 1)[1].split("private moveMouseBar", 1)[0]
        self.assertNotIn("this.menu", eligibility)
        self.assert_contains("this.state.virtualMouseVisible", eligibility)
        self.assert_contains(".onDisAppear(() => { this.release(); this.mouseBarGlobal = undefined; })", source)
        orb = source.split("private orbTouch(", 1)[1].split("private barTouch", 1)[0]
        self.assertLess(orb.index("this.release();"), orb.index("this.menu = this.menu ? '' : 'controls';"))


if __name__ == "__main__":
    unittest.main()
