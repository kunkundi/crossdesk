package cn.crossdesk.mobile;

import android.content.SharedPreferences;

final class RemotePointerScale {
    static final String KEY = "pointerScale";
    private static final int[] PERCENT = {100, 150, 200, 300};
    private static final String[] LABELS = {"1×", "1.5×", "2×", "3×"};

    private RemotePointerScale() {}

    private static int index(SharedPreferences defaults) {
        int percent = defaults.getInt(KEY, PERCENT[0]);
        for (int index = 0; index < PERCENT.length; index++) {
            if (PERCENT[index] == percent) return index;
        }
        return 0;
    }

    static float factor(SharedPreferences defaults) {
        return PERCENT[index(defaults)] / 100f;
    }

    static SegmentedControl picker(MobileUi ui, SharedPreferences defaults, Runnable onChange) {
        return new SegmentedControl(ui, LABELS, index(defaults), true, index -> {
            defaults.edit().putInt(KEY, PERCENT[index]).apply();
            onChange.run();
        });
    }
}
