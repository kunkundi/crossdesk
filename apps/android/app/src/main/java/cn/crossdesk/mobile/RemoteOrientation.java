package cn.crossdesk.mobile;

import android.app.Activity;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;

final class RemoteOrientation {
    static final String AUTO_ROTATE = "autoRotate";

    static boolean enabled(SharedPreferences profile, SharedPreferences global) {
        // Older versions only stored a global landscape lock, including for device profiles.
        return profile.getBoolean(AUTO_ROTATE, !global.getBoolean("autoLandscape", false));
    }

    static void apply(Activity activity, boolean autoRotate, boolean fullScreenPhone) {
        int orientation;
        if (!fullScreenPhone) {
            orientation = ActivityInfo.SCREEN_ORIENTATION_FULL_USER;
        } else if (autoRotate) {
            orientation = ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR;
        } else if (activity.getResources().getConfiguration().orientation == Configuration.ORIENTATION_LANDSCAPE) {
            // Keep the current side. SENSOR_LANDSCAPE still flips the display by 180 degrees.
            orientation = ActivityInfo.SCREEN_ORIENTATION_LOCKED;
        } else {
            orientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE;
        }
        if (activity.getRequestedOrientation() != orientation) activity.setRequestedOrientation(orientation);
    }
}
