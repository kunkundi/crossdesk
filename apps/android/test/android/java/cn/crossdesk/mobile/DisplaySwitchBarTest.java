package cn.crossdesk.mobile;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.view.View;
import androidx.test.platform.app.InstrumentationRegistry;
import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.FutureTask;

import static org.junit.Assert.*;

public class DisplaySwitchBarTest {
    private static JSONArray displays(int size) throws Exception {
        JSONArray list = new JSONArray();
        for (int i = 0; i < size; i++) list.put(new JSONObject().put("name", "Screen " + i));
        return list;
    }

    private static void touch(View bar, int action, int x, int y) {
        long now = SystemClock.uptimeMillis();
        MotionEvent event = MotionEvent.obtain(now, now, action, x, y, 0);
        try { assertTrue(bar.dispatchTouchEvent(event)); }
        finally { event.recycle(); }
    }

    private static void swipe(View bar, int dy) {
        touch(bar, MotionEvent.ACTION_DOWN, 12, 10);
        touch(bar, MotionEvent.ACTION_MOVE, 12, 10 + dy);
        touch(bar, MotionEvent.ACTION_UP, 12, 10 + dy);
    }

    @Test public void swipesAreLocalBoundedAndCancelWhenTheListChanges() throws Exception {
        FutureTask<Void> test = new FutureTask<>(() -> {
            Context app = InstrumentationRegistry.getInstrumentation().getTargetContext();
            String file = "display-switch-test-" + UUID.randomUUID();
            Context context = new ContextWrapper(app) {
                @Override public SharedPreferences getSharedPreferences(String name, int mode) {
                    return app.getSharedPreferences(file, mode);
                }
            };
            try {
                MobileUi ui = new MobileUi(context);
                List<Integer> requests = new ArrayList<>();
                DisplaySwitchBar bar = new DisplaySwitchBar(context, ui, requests::add, () -> {});
                JSONArray two = displays(2);
                bar.update(two, 0);
                assertTrue(bar.multiple());
                assertTrue(bar.getContentDescription().toString().endsWith("1/2"));
                int step = ui.dp(40);
                swipe(bar, step);
                swipe(bar, -step);
                bar.update(two, 1);
                swipe(bar, -step);
                swipe(bar, step);
                assertEquals(Arrays.asList(1, 0), requests);

                touch(bar, MotionEvent.ACTION_DOWN, 12, 10);
                bar.update(displays(1), 0);
                touch(bar, MotionEvent.ACTION_UP, 12, 10 - step);
                assertFalse(bar.multiple());
                bar.update(displays(12), 7);
                assertTrue(bar.getContentDescription().toString().endsWith("8/8"));
                swipe(bar, -step);
                touch(bar, MotionEvent.ACTION_DOWN, 12, 10);
                touch(bar, MotionEvent.ACTION_CANCEL, 12, 10);
                touch(bar, MotionEvent.ACTION_UP, 12, 10 + step);
                touch(bar, MotionEvent.ACTION_DOWN, 12, 10);
                touch(bar, MotionEvent.ACTION_MOVE, 12 + 2 * step, 10 + step);
                touch(bar, MotionEvent.ACTION_UP, 12 + 2 * step, 10 + step);
                assertEquals(Arrays.asList(1, 0), requests);

                SharedPreferences prefs = context.getSharedPreferences("settings", 0);
                prefs.edit().putBoolean("displaySwitchCollapsed", true)
                        .putBoolean("displaySwitchOnLeft", true).commit();
                DisplaySwitchBar restored = new DisplaySwitchBar(context, ui, requests::add, () -> {});
                restored.update(two, 1);
                assertTrue(restored.onLeft());
                swipe(restored, step);
                assertEquals(Arrays.asList(1, 0), requests);
                assertTrue(restored.performClick());
                assertFalse(prefs.getBoolean("displaySwitchCollapsed", true));
                swipe(restored, step);
                assertEquals(Arrays.asList(1, 0, 0), requests);
            } finally {
                app.deleteSharedPreferences(file);
            }
            return null;
        });
        InstrumentationRegistry.getInstrumentation().runOnMainSync(test);
        test.get();
    }
}
