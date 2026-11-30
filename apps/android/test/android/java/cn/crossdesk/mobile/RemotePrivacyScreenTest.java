package cn.crossdesk.mobile;

import org.json.JSONException;
import org.json.JSONObject;
import org.junit.Test;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

public class RemotePrivacyScreenTest {
    private static final String OVERLAP = "A visible window may overlap privacy coverage";

    private static JSONObject status(int state, long revision, String reason) throws JSONException {
        return new JSONObject().put("type", 10).put("privacy_status", new JSONObject()
                .put("state", state).put("revision", revision).put("reason", reason)
                .put("supported", true).put("overlay_active", state == 3)
                .put("remote_paused", false).put("input_block_supported", true)
                .put("input_blocked", state == 3));
    }

    @Test public void offKeepsFailureVisibleAndAllowsRetry() throws JSONException {
        RemotePrivacyScreen screen = new RemotePrivacyScreen();
        screen.receive(status(3, 1, "Privacy screen is on"), 1000);
        screen.receive(status(5, 2, OVERLAP), 1100);
        screen.receive(status(1, 3, "High-band privacy screen available"), 3100);
        screen.receive(status(1, 3, "High-band privacy screen available"), 9000);

        assertFalse(screen.enabled(9100));
        assertTrue(screen.canToggle(9100));
        assertEquals(L10n.tr("隐私屏已关闭"), screen.buttonTitle(9100));
        assertEquals(L10n.tr("隐私屏异常") + "：" + OVERLAP, screen.feedback(9100));
    }

    @Test public void retryCanReplaceFailureAndSuccessClearsIt() throws JSONException {
        RemotePrivacyScreen screen = new RemotePrivacyScreen();
        screen.receive(status(5, 1, OVERLAP), 1000);
        screen.receive(status(1, 2, "Available"), 3000);
        assertTrue(screen.begin(3100) > 0);
        assertEquals("", screen.feedback(3100));

        screen.receive(status(5, 3, "Retry failed"), 3200);
        screen.receive(status(1, 4, "Available"), 5200);
        assertEquals(L10n.tr("隐私屏异常") + "：Retry failed", screen.feedback(5200));

        assertTrue(screen.begin(5300) > 0);
        screen.receive(status(3, 5, "Privacy screen is on"), 5400);
        screen.receive(status(1, 6, "Privacy screen is off"), 5500);
        screen.receive(status(5, 3, "Retry failed"), 5600);
        assertEquals("", screen.feedback(5600));
    }
}
