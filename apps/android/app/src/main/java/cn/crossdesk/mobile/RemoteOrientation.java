package cn.crossdesk.mobile;

import android.app.Activity;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;

final class RemoteOrientation {
    private static final String AUTO_ROTATE = "autoRotate";
    private static final String LOCKED_LANDSCAPE = "lockedLandscape";

    static boolean enabled(SharedPreferences profile, SharedPreferences global) {
        // Older versions only stored a global landscape lock, including for device profiles.
        return profile.getBoolean(AUTO_ROTATE, !global.getBoolean("autoLandscape", false));
    }

    private static boolean lockedLandscape(SharedPreferences profile, SharedPreferences global) {
        // A saved autoRotate=false had no direction. Only the older explicit landscape option implies landscape.
        return profile.getBoolean(LOCKED_LANDSCAPE,
                !profile.contains(AUTO_ROTATE) && global.getBoolean("autoLandscape", false));
    }

    static void copyDefaults(SharedPreferences global, SharedPreferences.Editor profile) {
        profile.putBoolean(AUTO_ROTATE, enabled(global, global))
                .putBoolean(LOCKED_LANDSCAPE, lockedLandscape(global, global));
    }

    private static boolean isLandscape(Activity activity) {
        return activity.getResources().getConfiguration().orientation == Configuration.ORIENTATION_LANDSCAPE;
    }

    static void setEnabled(Activity activity, SharedPreferences profile, boolean enabled) {
        SharedPreferences.Editor edit = profile.edit().putBoolean(AUTO_ROTATE, enabled);
        if (!enabled) edit.putBoolean(LOCKED_LANDSCAPE, isLandscape(activity));
        edit.apply();
    }

    static void apply(Activity activity, SharedPreferences profile, SharedPreferences global, boolean fullScreenPhone) {
        int orientation;
        if (!fullScreenPhone) {
            orientation = ActivityInfo.SCREEN_ORIENTATION_FULL_USER;
        } else if (enabled(profile, global)) {
            // Rotate this session independently of the phone's rotation lock.
            orientation = ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR;
        } else {
            boolean landscape = lockedLandscape(profile, global);
            if (landscape == isLandscape(activity)) {
                // Keep the current side, including reverse landscape.
                orientation = ActivityInfo.SCREEN_ORIENTATION_LOCKED;
            } else {
                // Restore the saved direction after reconnecting or leaving multi-window mode.
                orientation = landscape ? ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE : ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
            }
        }
        if (activity.getRequestedOrientation() != orientation) activity.setRequestedOrientation(orientation);
    }
}
