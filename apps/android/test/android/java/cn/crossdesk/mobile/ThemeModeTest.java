package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.graphics.Color;
import android.view.ContextThemeWrapper;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;
import org.junit.Test;
import org.junit.runner.RunWith;

import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class ThemeModeTest {
    @Test public void systemFollowsNightConfigurationAndOverridesStayFixed() {
        Configuration config = new Configuration();
        config.uiMode = Configuration.UI_MODE_TYPE_NORMAL | Configuration.UI_MODE_NIGHT_NO;
        assertFalse(ThemeMode.Choice.SYSTEM.isDark(config));
        assertTrue(ThemeMode.Choice.DARK.isDark(config));
        config.uiMode = Configuration.UI_MODE_TYPE_NORMAL | Configuration.UI_MODE_NIGHT_YES;
        assertTrue(ThemeMode.Choice.SYSTEM.isDark(config));
        assertFalse(ThemeMode.Choice.LIGHT.isDark(config));
    }

    @Test public void choiceDefaultsToSystemAndIsSaved() {
        Context context = InstrumentationRegistry.getInstrumentation().getTargetContext();
        SharedPreferences preferences = context.getSharedPreferences("theme-mode-test", Context.MODE_PRIVATE);
        preferences.edit().clear().commit();
        try {
            assertEquals(ThemeMode.Choice.SYSTEM, ThemeMode.read(preferences));
            for (ThemeMode.Choice choice : ThemeMode.CHOICES) {
                ThemeMode.save(preferences, choice);
                assertEquals(choice, ThemeMode.read(preferences));
            }
        } finally { preferences.edit().clear().commit(); }
    }

    @Test public void darkTextAndActionsRemainReadableOnSurfaces() {
        Context context = InstrumentationRegistry.getInstrumentation().getTargetContext();
        MobileUi light = new MobileUi(new ContextThemeWrapper(context, R.style.AppThemeLight));
        MobileUi dark = new MobileUi(new ContextThemeWrapper(context, R.style.AppThemeDark));
        assertFalse(light.dark);
        assertTrue(dark.dark);
        for (int background : new int[]{dark.background, dark.surface, dark.control, dark.selection}) {
            assertTrue(contrast(dark.ink, background) >= 4.5);
        }
        for (int foreground : new int[]{dark.secondary, dark.blue, dark.red, dark.green}) {
            assertTrue(contrast(foreground, dark.surface) >= 4.5);
        }
        assertTrue(contrast(Color.WHITE, MobileUi.PRIMARY_FILL) >= 4.5);
    }

    private static double contrast(int lighter, int darker) {
        double a = Color.luminance(lighter), b = Color.luminance(darker);
        return (Math.max(a, b) + .05) / (Math.min(a, b) + .05);
    }
}
