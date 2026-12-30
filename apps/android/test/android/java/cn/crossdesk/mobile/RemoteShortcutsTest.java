package cn.crossdesk.mobile;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;
import java.util.Arrays;
import java.util.Collections;
import org.junit.Test;
import org.junit.runner.RunWith;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class RemoteShortcutsTest {
    @Test public void standaloneShiftCanBePinnedWithoutChangingDefaultShortcuts() {
        Context target = InstrumentationRegistry.getInstrumentation().getTargetContext();
        SharedPreferences prefs = target.getSharedPreferences("test_standalone_shift", Context.MODE_PRIVATE);
        assertTrue(prefs.edit().clear().commit());
        Context isolated = new ContextWrapper(target) {
            @Override public SharedPreferences getSharedPreferences(String name, int mode) {
                return prefs;
            }
        };
        try {
            RemoteShortcuts shortcuts = new RemoteShortcuts(isolated);
            for (String os : RemoteShortcuts.PLATFORMS) {
                assertEquals(Arrays.asList("esc", "tab", "copy", "paste"), shortcuts.pins(os));
                RemoteShortcuts.Item shift = shortcuts.items(os).stream()
                        .filter(item -> item.group.equals("keys") && item.key == 0x10)
                        .findFirst().orElseThrow(() -> new AssertionError("Missing Shift for " + os));
                assertEquals("Shift", shift.chord());
                assertEquals(0, shift.modifiers.length);
                assertFalse(shift.service);
                shortcuts.pins(os, Collections.singletonList(shift.id));
                assertEquals(shift.id, new RemoteShortcuts(isolated).pinned(os).get(0).id);
            }
        } finally {
            // Wait for pending pin writes before the next instrumentation run.
            prefs.edit().clear().commit();
        }
    }
}
