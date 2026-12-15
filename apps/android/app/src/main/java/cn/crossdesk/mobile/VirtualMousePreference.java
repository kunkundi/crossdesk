package cn.crossdesk.mobile;

import android.content.SharedPreferences;

/**
 * Saved visibility of the virtual mouse bar, independent of the pointer mode.
 * The in-session menu and the Android settings page write the same value, so a
 * new connection or an app restart starts with the last explicit choice.
 */
final class VirtualMousePreference {
    static final String KEY = "virtualMouseVisible";
    static final String FIXED_POINTER_KEY = "fixedMousePointer";
    static final String INVERT_WHEEL_KEY = "invertWheel";
    private final SharedPreferences preferences;

    VirtualMousePreference(SharedPreferences preferences) {
        this.preferences = preferences;
    }

    /** Upgrading installs have no saved value and stay visible as before. */
    boolean visible() {
        return preferences.getBoolean(KEY, true);
    }

    void setVisible(boolean value) {
        preferences.edit().putBoolean(KEY, value).apply();
    }

    /** Session actions persist immediately so a reconnect reuses the choice. */
    boolean toggle() {
        boolean next = !visible();
        setVisible(next);
        return next;
    }

    /**
     * Game mode and picture-in-picture temporarily hide the bar
     * without overwriting the user’s visibility preference.
     */
    static boolean shown(boolean preference, boolean gameMode, boolean pictureInPicture, boolean waiting) {
        return preference && !gameMode && !pictureInPicture && !waiting;
    }
}
