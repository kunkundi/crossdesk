package cn.crossdesk.mobile;

import android.app.UiModeManager;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.os.Build;

final class ThemeMode {
    enum Choice {
        SYSTEM("system", "跟随系统主题"), LIGHT("light", "亮色"), DARK("dark", "暗色");

        final String value, label;
        Choice(String value, String label) { this.value = value; this.label = label; }

        boolean isDark(Configuration config) {
            return this == DARK || (this == SYSTEM &&
                    (config.uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES);
        }
    }

    private static final String KEY = "themeMode";
    static final Choice[] CHOICES = Choice.values();

    static Choice read(SharedPreferences preferences) {
        String value = preferences.getString(KEY, Choice.SYSTEM.value);
        for (Choice choice : CHOICES) if (choice.value.equals(value)) return choice;
        return Choice.SYSTEM;
    }

    static void save(SharedPreferences preferences, Choice choice) {
        preferences.edit().putString(KEY, choice.value).apply();
    }

    // Android 12+ also uses the persisted per-app override for the starting window.
    static void applyToSystem(Context context, Choice choice) {
        if (Build.VERSION.SDK_INT < 31) return;
        context.getSystemService(UiModeManager.class).setApplicationNightMode(switch (choice) {
            case LIGHT -> UiModeManager.MODE_NIGHT_NO;
            case DARK -> UiModeManager.MODE_NIGHT_YES;
            case SYSTEM -> UiModeManager.MODE_NIGHT_AUTO;
        });
    }

    static String[] labels() {
        String[] labels = new String[CHOICES.length];
        for (int i = 0; i < labels.length; i++) labels[i] = L10n.tr(CHOICES[i].label);
        return labels;
    }

    private ThemeMode() {}
}
