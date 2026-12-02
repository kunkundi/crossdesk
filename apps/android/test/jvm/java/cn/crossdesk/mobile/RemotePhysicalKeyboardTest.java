package cn.crossdesk.mobile;

import static android.view.KeyEvent.*;
import java.util.ArrayList;
import java.util.List;

final class RemotePhysicalKeyboardTest {
    private static final int A = 1, B = 2;
    private static final class Fixture {
        final List<String> events = new ArrayList<>();
        final RemotePhysicalKeyboard keyboard = new RemotePhysicalKeyboard((code, down) ->
                events.add(Integer.toHexString(code) + (down ? "+" : "-")));
        void down(int device, int key) { require(keyboard.down(device, key, true, 0, code -> true)); }
        void repeat(int device, int key) { require(keyboard.down(device, key, true, 1, code -> true)); }
        void up(int device, int key) { require(keyboard.up(device, key)); }
        void expect(String... expected) {
            if (!events.equals(List.of(expected))) throw new AssertionError("expected " + List.of(expected) + ", got " + events);
            events.clear();
        }
    }

    private static void require(boolean condition) {
        if (!condition) throw new AssertionError("unexpected dispatch result");
    }

    private static void defaultsPreserveCtrlAltCapsAndShift() {
        Fixture f = new Fixture();
        f.down(A, KEYCODE_CTRL_RIGHT); f.down(A, KEYCODE_C); f.up(A, KEYCODE_C); f.up(A, KEYCODE_CTRL_RIGHT);
        f.down(A, KEYCODE_ALT_LEFT); f.down(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_ALT_LEFT);
        f.down(A, KEYCODE_SHIFT_RIGHT); f.down(A, KEYCODE_DPAD_LEFT); f.up(A, KEYCODE_DPAD_LEFT); f.up(A, KEYCODE_SHIFT_RIGHT);
        f.expect("11+", "43+", "43-", "11-", "12+", "14+", "14-", "12-", "10+", "25+", "25-", "10-");
    }

    private static void rightCtrlMapsWinAndKeepsRouteThroughToggle() {
        Fixture f = new Fixture();
        f.keyboard.setRightCtrlAsWin(true);
        f.down(A, KEYCODE_CTRL_LEFT); f.up(A, KEYCODE_CTRL_LEFT);
        f.down(A, KEYCODE_CTRL_RIGHT); f.repeat(A, KEYCODE_CTRL_RIGHT);
        require(f.keyboard.hasShortcutModifier());
        f.down(A, KEYCODE_R); f.up(A, KEYCODE_R);
        f.keyboard.setRightCtrlAsWin(false);
        f.up(A, KEYCODE_CTRL_RIGHT);
        require(!f.keyboard.hasShortcutModifier());
        f.down(A, KEYCODE_CTRL_RIGHT); f.up(A, KEYCODE_CTRL_RIGHT);
        f.expect("11+", "11-", "5b+", "52+", "52-", "5b-", "11+", "11-");
    }

    private static void altCapsUsesExistingAltAndOneTabPerCapsPress() {
        Fixture f = new Fixture();
        f.keyboard.setAltCapsAsAltTab(true);
        f.down(A, KEYCODE_ALT_RIGHT);
        for (int i = 0; i < 2; i++) {
            f.down(A, KEYCODE_CAPS_LOCK); f.repeat(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_CAPS_LOCK);
        }
        f.up(A, KEYCODE_ALT_RIGHT);
        f.down(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_CAPS_LOCK);
        f.down(A, KEYCODE_CTRL_RIGHT); f.up(A, KEYCODE_CTRL_RIGHT); // Other switch still off.
        f.expect("12+", "9+", "9-", "9+", "9-", "12-", "14+", "14-", "11+", "11-");
    }

    private static void altCapsKeepsRouteWhenAltGoesUpOrMappingChanges() {
        Fixture f = new Fixture();
        f.keyboard.setAltCapsAsAltTab(true);
        f.down(A, KEYCODE_ALT_LEFT); f.down(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_ALT_LEFT);
        f.keyboard.setAltCapsAsAltTab(false);
        f.repeat(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_CAPS_LOCK);
        f.expect("12+", "9+", "12-", "9-");
        f.down(A, KEYCODE_ALT_LEFT); f.down(A, KEYCODE_CAPS_LOCK);
        f.keyboard.setAltCapsAsAltTab(true);
        f.up(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_ALT_LEFT);
        f.expect("12+", "14+", "14-", "12-");
    }

    private static void codelessAndImeRoutingDoNotInventRemotePresses() {
        Fixture f = new Fixture();
        f.keyboard.setRightCtrlAsWin(true);
        f.keyboard.setAltCapsAsAltTab(true);
        require(!f.keyboard.down(A, KEYCODE_UNKNOWN, true, 0, code -> true));
        require(!f.keyboard.down(A, KEYCODE_B, true, 0, code -> false));
        require(!f.keyboard.down(A, KEYCODE_B, true, 1, code -> true));
        require(!f.keyboard.up(A, KEYCODE_B));
        require(f.keyboard.down(A, KEYCODE_CTRL_RIGHT, false, 0, code -> code == 0x11));
        f.up(A, KEYCODE_CTRL_RIGHT);
        require(f.keyboard.down(A, KEYCODE_ALT_LEFT, false, 0, code -> true));
        f.down(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_ALT_LEFT);
        f.down(A, KEYCODE_ALT_LEFT);
        require(f.keyboard.down(A, KEYCODE_CAPS_LOCK, false, 0, code -> code == 0x14));
        f.up(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_ALT_LEFT);
        f.expect("11+", "11-", "12+", "14+", "14-", "12-", "12+", "14+", "14-", "12-");
    }

    private static void altAndCapsMustComeFromSameKeyboard() {
        Fixture f = new Fixture();
        f.keyboard.setAltCapsAsAltTab(true);
        f.down(A, KEYCODE_ALT_LEFT);
        f.down(B, KEYCODE_CAPS_LOCK); f.up(B, KEYCODE_CAPS_LOCK);
        f.down(B, KEYCODE_ALT_RIGHT); f.up(A, KEYCODE_ALT_LEFT);
        f.down(B, KEYCODE_CAPS_LOCK); f.up(B, KEYCODE_CAPS_LOCK); f.up(B, KEYCODE_ALT_RIGHT);
        f.expect("12+", "14+", "14-", "9+", "9-", "12-");
    }

    private static void nativeAndRemappedKeysShareOwnershipOfEachRemoteCode() {
        Fixture f = new Fixture();
        f.keyboard.setRightCtrlAsWin(true);
        f.keyboard.setAltCapsAsAltTab(true);
        f.down(A, KEYCODE_META_LEFT); f.down(A, KEYCODE_META_RIGHT); f.down(B, KEYCODE_CTRL_RIGHT);
        f.up(A, KEYCODE_META_LEFT); f.up(B, KEYCODE_CTRL_RIGHT); f.up(A, KEYCODE_META_RIGHT);
        f.down(A, KEYCODE_ALT_LEFT); f.down(A, KEYCODE_ALT_RIGHT);
        f.down(B, KEYCODE_TAB); f.down(A, KEYCODE_CAPS_LOCK); f.up(B, KEYCODE_TAB);
        f.repeat(A, KEYCODE_CAPS_LOCK); f.up(A, KEYCODE_CAPS_LOCK);
        f.up(A, KEYCODE_ALT_LEFT); f.up(A, KEYCODE_ALT_RIGHT);
        f.expect("5b+", "5b-", "12+", "9+", "9-", "12-");
    }

    private static void unplugReleasesOnlyKeysWithoutAnotherOwner() {
        Fixture f = new Fixture();
        f.keyboard.setRightCtrlAsWin(true);
        f.keyboard.setAltCapsAsAltTab(true);
        f.down(A, KEYCODE_ALT_LEFT); f.down(A, KEYCODE_CAPS_LOCK); f.down(A, KEYCODE_CTRL_RIGHT);
        f.down(B, KEYCODE_META_RIGHT); f.down(B, KEYCODE_ALT_RIGHT);
        f.keyboard.releaseDevice(A);
        require(!f.keyboard.up(A, KEYCODE_CAPS_LOCK));
        f.expect("12+", "9+", "5b+", "9-");
        f.keyboard.releaseDevice(B); f.keyboard.releaseDevice(B);
        f.expect("5b-", "12-");
    }

    private static void resetReleasesInReverseAndRejectsLateRepeatAndUp() {
        Fixture f = new Fixture();
        f.keyboard.setRightCtrlAsWin(true);
        f.keyboard.setAltCapsAsAltTab(true);
        f.down(A, KEYCODE_CTRL_RIGHT); f.down(B, KEYCODE_ALT_RIGHT); f.down(B, KEYCODE_CAPS_LOCK);
        f.keyboard.releaseAll(); f.keyboard.releaseAll();
        require(!f.keyboard.hasShortcutModifier());
        require(!f.keyboard.down(B, KEYCODE_CAPS_LOCK, true, 1, code -> true));
        require(!f.keyboard.up(B, KEYCODE_CAPS_LOCK));
        f.expect("5b+", "12+", "9+", "9-", "12-", "5b-");
        f.down(A, KEYCODE_CTRL_RIGHT); f.down(A, KEYCODE_V); f.up(A, KEYCODE_V); f.up(A, KEYCODE_CTRL_RIGHT);
        f.expect("5b+", "56+", "56-", "5b-");
    }

    private static void normalRepeatRetainsDownRouteAcrossFocusChanges() {
        Fixture f = new Fixture();
        f.down(A, KEYCODE_A);
        require(f.keyboard.down(A, KEYCODE_A, true, 2, code -> false));
        f.up(A, KEYCODE_A);
        f.expect("41+", "41+", "41-");
    }

    public static void main(String[] args) {
        defaultsPreserveCtrlAltCapsAndShift();
        rightCtrlMapsWinAndKeepsRouteThroughToggle();
        altCapsUsesExistingAltAndOneTabPerCapsPress();
        altCapsKeepsRouteWhenAltGoesUpOrMappingChanges();
        codelessAndImeRoutingDoNotInventRemotePresses();
        altAndCapsMustComeFromSameKeyboard();
        nativeAndRemappedKeysShareOwnershipOfEachRemoteCode();
        unplugReleasesOnlyKeysWithoutAnotherOwner();
        resetReleasesInReverseAndRejectsLateRepeatAndUp();
        normalRepeatRetainsDownRouteAcrossFocusChanges();
        System.out.println("10 hardware keyboard routing tests passed");
    }
}
