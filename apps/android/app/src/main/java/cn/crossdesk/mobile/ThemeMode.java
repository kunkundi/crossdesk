package cn.crossdesk.mobile;

import android.content.SharedPreferences;
import android.content.res.Configuration;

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

    static String[] labels() {
        String[] labels = new String[CHOICES.length];
        for (int i = 0; i < labels.length; i++) labels[i] = L10n.tr(CHOICES[i].label);
        return labels;
    }

    private ThemeMode() {}
}
