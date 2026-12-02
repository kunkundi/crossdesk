package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import androidx.test.platform.app.InstrumentationRegistry;
import org.junit.*;
import java.util.UUID;
import static org.junit.Assert.*;

public class VirtualMousePreferenceTest {
    private Context context;
    private String name;
    private SharedPreferences options;
    private VirtualMousePreference preference;

    @Before public void setup(){
        context=InstrumentationRegistry.getInstrumentation().getTargetContext();
        name="virtual-mouse-"+UUID.randomUUID();
        options=context.getSharedPreferences(name,0);
        preference=new VirtualMousePreference(options);
    }
    @After public void cleanup(){
        context.deleteSharedPreferences(name);
    }

    @Test public void upgradeStartsVisibleAndSurvivesRecreation(){
        // No saved value means an install upgraded from a build without the preference.
        assertTrue(preference.visible());
        preference.setVisible(false);
        assertFalse(preference.visible());
        // A new connection or app restart reads the same saved value.
        assertFalse(new VirtualMousePreference(options).visible());
        preference.setVisible(true);
        assertTrue(new VirtualMousePreference(options).visible());
    }

    @Test public void sessionToggleSavesTheSamePreferenceAsSettings(){
        assertTrue(preference.visible());
        assertFalse(preference.toggle());
        assertFalse(options.getBoolean(VirtualMousePreference.KEY,true));
        // The settings page and the session menu must not diverge.
        assertFalse(new VirtualMousePreference(options).visible());
        assertTrue(preference.toggle());
        assertTrue(options.getBoolean(VirtualMousePreference.KEY,false));
    }

    @Test public void pointerModeAndTemporaryHidingDoNotChangeThePreference(){
        assertTrue(preference.visible());
        // Game mode, native touch and picture-in-picture hide the bar while active
        // and must leave the saved preference untouched.
        assertFalse(VirtualMousePreference.shown(true,true,false,false,false));
        assertFalse(VirtualMousePreference.shown(true,false,true,false,false));
        assertFalse(VirtualMousePreference.shown(true,false,false,true,false));
        assertFalse(VirtualMousePreference.shown(true,false,false,false,true));
        assertTrue(preference.visible());
        assertTrue(VirtualMousePreference.shown(true,false,false,false,false));
        // A hidden preference stays hidden once the temporary condition ends.
        preference.setVisible(false);
        assertFalse(VirtualMousePreference.shown(false,false,false,false,false));
    }

}
