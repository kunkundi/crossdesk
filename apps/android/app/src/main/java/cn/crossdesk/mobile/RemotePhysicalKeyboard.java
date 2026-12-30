package cn.crossdesk.mobile;

import android.os.Build;
import android.view.InputDevice;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.Consumer;
import java.util.function.IntPredicate;

/** Tracks Activity key dispatch independently of Android views, IME edits and screen shortcuts. */
final class RemotePhysicalKeyboard {
    interface Sender { void key(int code, boolean down); }

    private static final int TAB = 0x09, SHIFT = 0x10, CTRL = 0x11, ALT = 0x12, WIN = 0x5B;
    private static final int SCAN_ESC = 1; // Linux input-event-codes.h: KEY_ESC
    private static final int SCAN_BACK = 158; // Linux KEY_BACK
    private final Sender sender;
    private final Consumer<String> commit;
    private final Map<Integer, Integer> accents = new HashMap<>();
    private final Map<Long, Press> presses = new HashMap<>();
    // Different keys/devices can own the same remote code. Keep first-down order for cleanup.
    private final Set<Integer> held = new LinkedHashSet<>();
    private boolean altCapsAsAltTab;

    RemotePhysicalKeyboard(Sender sender, Consumer<String> commit) {
        this.sender = sender;
        this.commit = commit;
    }

    void setAltCapsAsAltTab(boolean enabled) { altCapsAsAltTab = enabled; }

    private boolean holdsModifier(int family) {
        for (int key : held) if (KeyMap.family(key) == family) return true;
        return false;
    }
    boolean hasShortcutModifier() { return holdsModifier(CTRL) || holdsModifier(ALT) || holdsModifier(WIN); }
    boolean isHeld(int code) { return held.contains(code); }

    // Keep repeats and key-up local even if the shortcut's modifiers go up first.
    void consumeLocally(KeyEvent event) {
        up(event.getDeviceId(), event.getKeyCode());
        presses.put(identity(event.getDeviceId(), event.getKeyCode()), new Press(0, true, false));
    }

    boolean down(KeyEvent event, boolean hardware, boolean layoutText, boolean preferImeKeys, boolean swapCtrlCmd,
                 IntPredicate forwardNewPress) {
        return down(event, hardware, layoutText, preferImeKeys, swapCtrlCmd,
                KeyMap.windowsCode(event.getKeyCode()), false, forwardNewPress);
    }

    boolean down(KeyEvent event, boolean hardware, boolean layoutText, boolean preferImeKeys, boolean swapCtrlCmd,
                 int code, boolean mapped, IntPredicate forwardNewPress) {
        int device = event.getDeviceId(), key = event.getKeyCode();
        long id = identity(device, key);
        if (!layoutText) accents.remove(device);
        if (event.getRepeatCount() != 0) {
            Press existing = presses.get(id);
            if (existing == null) return false;
            if (existing.code == 0) {
                if (layoutText) typeCharacter(event);
            } else if (existing.repeatable) sender.key(existing.code, true);
            return true;
        }
        // Android can deliver a new first down after dropping the previous up.
        up(device, key);

        boolean capsAsTab = !mapped && hardware && altCapsAsAltTab && key == KeyEvent.KEYCODE_CAPS_LOCK
                && (isPhysicalAlt(device, KeyEvent.KEYCODE_ALT_LEFT) || isPhysicalAlt(device, KeyEvent.KEYCODE_ALT_RIGHT));
        if (capsAsTab) code = TAB;
        else if (hardware && swapCtrlCmd && (code == CTRL || code == WIN)) code = code == CTRL ? WIN : CTRL;
        else if (isEscBack(event)) code = 0x1B;
        if (!forwardNewPress.test(KeyMap.family(code))) {
            accents.remove(device);
            return false;
        }
        if (hardware && layoutText && !capsAsTab) {
            int typingKey = preferImeKeys ? imeTypingKey(event, code) : 0;
            if (typingKey != 0) {
                code = typingKey;
            } else if (typeCharacter(event)) {
                presses.put(id, new Press(0, true, false)); // No remote key-up for a text commit.
                return true;
            }
        }
        if (!modifier(code) && key != KeyEvent.KEYCODE_CAPS_LOCK) accents.remove(device);
        if (code == 0) return false;

        // Alt is already held remotely. Replace only Caps, and cycle once per press even if
        // Android repeats Caps (including after Alt goes up before Caps).
        presses.put(id, new Press(code, hardware, !capsAsTab && !modifier(code)));
        if (held.add(code)) sender.key(code, true);
        return true;
    }

    // Right Alt can select a character or act as an ordinary shortcut. Only
    // treat it as AltGr when the device's own character map changes the result.
    boolean layoutChord(KeyEvent event) {
        if (event.isCtrlPressed() || event.isMetaPressed() || holdsModifier(CTRL) || holdsModifier(WIN)) return false;
        if (!event.isAltPressed() && !holdsModifier(ALT)) return true;
        int meta = event.getMetaState();
        int alt = KeyEvent.META_ALT_ON | KeyEvent.META_ALT_LEFT_ON | KeyEvent.META_ALT_RIGHT_ON;
        return (meta & KeyEvent.META_ALT_RIGHT_ON) != 0 && (meta & KeyEvent.META_ALT_LEFT_ON) == 0
                && event.getUnicodeChar() != 0 && event.getUnicodeChar() != event.getUnicodeChar(meta & ~alt);
    }

    // Remote IMEs need key edges for composition and candidate selection.
    // Keep dead-key sequences and AltGr characters on the layout-text path.
    private int imeTypingKey(KeyEvent event, int code) {
        if (accents.containsKey(event.getDeviceId()) || hasShortcutModifier() ||
                event.isAltPressed() || event.isCtrlPressed() || event.isMetaPressed()) return 0;
        int ch = event.getUnicodeChar();
        if (ch >= 'a' && ch <= 'z') return ch - 'a' + 'A';
        if (ch >= 'A' && ch <= 'Z') return ch;
        if (ch < ' ' || ch > '~') return 0;
        // OEM and number-row keys can produce other symbols on a local layout.
        return KeyMap.ascii((char) ch) == (code | (event.isShiftPressed() ? 0x100 : 0)) ? code : 0;
    }

    private boolean typeCharacter(KeyEvent event) {
        int key = event.getKeyCode();
        if (key >= KeyEvent.KEYCODE_NUMPAD_0 && key <= KeyEvent.KEYCODE_NUMPAD_RIGHT_PAREN
                || !layoutChord(event)) return false;
        int value = event.getUnicodeChar();
        int device = event.getDeviceId();
        boolean dead = (value & KeyCharacterMap.COMBINING_ACCENT) != 0;
        int cp = value & KeyCharacterMap.COMBINING_ACCENT_MASK;
        if (!Character.isValidCodePoint(cp) || Character.isISOControl(cp)
                || cp == ' ' && !accents.containsKey(device)) return false;
        Integer accent = accents.remove(device);
        if (accent != null) {
            int composed = KeyEvent.getDeadChar(accent, cp);
            if (composed != 0) { commit.accept(new String(Character.toChars(composed))); return true; }
            commit.accept(new String(Character.toChars(accent)));
        }
        if (dead) accents.put(device, cp);
        else commit.accept(new String(Character.toChars(cp)));
        return true;
    }

    boolean up(int device, int key) {
        Press press = presses.remove(identity(device, key));
        if (press == null) return false;
        if (press.code != 0) releaseIfUnowned(press.code);
        return true;
    }

    void releaseDevice(int device) {
        accents.remove(device);
        presses.keySet().removeIf(id -> (int) (id >> 32) == device);
        releaseUnowned();
    }

    void resetTextContext() { accents.clear(); }

    void releaseAll() {
        resetTextContext();
        presses.clear();
        releaseUnowned();
    }

    private void releaseUnowned() {
        List<Integer> codes = new ArrayList<>(held);
        for (int i = codes.size() - 1; i >= 0; i--) releaseIfUnowned(codes.get(i));
    }

    private void releaseIfUnowned(int code) {
        for (Press press : presses.values()) if (press.code == code) return;
        if (held.remove(code)) sender.key(code, false);
    }

    private boolean isPhysicalAlt(int device, int key) {
        Press press = presses.get(identity(device, key));
        return press != null && press.hardware && KeyMap.family(press.code) == ALT;
    }

    static boolean isEscBack(KeyEvent event) {
        if (event.getKeyCode() != KeyEvent.KEYCODE_BACK || !event.isFromSource(InputDevice.SOURCE_KEYBOARD)
                || (event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) != 0) return false;
        // A compatibility layer can preserve KEY_ESC even if it loses the device ID.
        if (event.getScanCode() == SCAN_ESC) return true;
        // The Honor GT2 Pro smart keyboard reports Esc as Linux KEY_BACK on this tablet.
        if (event.getScanCode() != SCAN_BACK || !"CHG-W60".equals(Build.MODEL)
                || (event.getFlags() & KeyEvent.FLAG_VIRTUAL_HARD_KEY) != 0) return false;
        InputDevice device = event.getDevice();
        return device != null && !device.isVirtual()
                && device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC;
    }

    private static boolean modifier(int code) {
        code = KeyMap.family(code);
        return code == SHIFT || code == CTRL || code == ALT || code == WIN;
    }

    private static long identity(int device, int key) { return ((long) device << 32) | (key & 0xffffffffL); }

    private static final class Press {
        final int code;
        final boolean hardware, repeatable;
        Press(int code, boolean hardware, boolean repeatable) {
            this.code = code;
            this.hardware = hardware;
            this.repeatable = repeatable;
        }
    }
}
