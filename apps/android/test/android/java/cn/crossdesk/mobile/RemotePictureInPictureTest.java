package cn.crossdesk.mobile;

import org.junit.Test;

import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

public class RemotePictureInPictureTest {
    @Test public void autoEnterPreferenceIsIndependentOfPipEligibility() {
        RemotePictureInPicture pictureInPicture = new RemotePictureInPicture();
        assertFalse(pictureInPicture.canAutoEnter());

        pictureInPicture.connected();
        pictureInPicture.videoSize(1280, 720);
        assertTrue(pictureInPicture.canEnter());
        assertTrue(pictureInPicture.canAutoEnter());

        pictureInPicture.setAutoEnterEnabled(false);
        assertTrue(pictureInPicture.canEnter());
        assertFalse(pictureInPicture.canAutoEnter());

        pictureInPicture.setAutoEnterEnabled(true);
        assertTrue(pictureInPicture.canAutoEnter());
        pictureInPicture.choosingDocument(true);
        assertFalse(pictureInPicture.canAutoEnter());
    }
}
