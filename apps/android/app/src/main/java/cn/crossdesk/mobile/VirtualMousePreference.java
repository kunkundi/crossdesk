package cn.crossdesk.mobile;

import android.content.SharedPreferences;

/**
 * Saved visibility of the virtual mouse bar, independent of the pointer mode.
 * The in-session menu and the Android settings page write the same value, so a
 * new connection or an app restart starts with the last explicit choice.
 */
final class VirtualMousePreference {
    static final String KEY = "virtualMouseVisible";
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
     * Game mode, native touch and picture-in-picture hide the bar for as long as
     * they last; none of them is a preference, so nothing here is saved.
     */
    static boolean shown(boolean preference, boolean gameMode, boolean nativeTouch,
                         boolean pictureInPicture, boolean waiting) {
        return preference && !gameMode && !nativeTouch && !pictureInPicture && !waiting;
    }
}
