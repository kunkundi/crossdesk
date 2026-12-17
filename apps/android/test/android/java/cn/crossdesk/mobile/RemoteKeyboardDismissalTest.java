package cn.crossdesk.mobile;

import android.content.Context;
import android.os.CancellationSignal;
import android.view.ContextThemeWrapper;
import android.view.View;
import android.widget.FrameLayout;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.filters.SdkSuppress;
import androidx.test.platform.app.InstrumentationRegistry;
import java.io.File;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.concurrent.FutureTask;
import org.junit.Test;
import org.junit.runner.RunWith;
import static org.junit.Assert.*;

/** Exercise typed insets deterministically without a remote session or a real IME. */
@RunWith(AndroidJUnit4.class)
@SdkSuppress(minSdkVersion = 30)
public class RemoteKeyboardDismissalTest {
    @Test public void initialHiddenInsetsDoNotDismissAnOpeningKeyboard() throws Exception {
        onMain(() -> {
            Fixture fixture = new Fixture();
            fixture.insets(0, false);
            fixture.assertOpen(fixture.toolbarHeight);
        });
    }

    @Test public void systemHideReleasesFocusAndClearsVideoObstruction() throws Exception {
        onMain(() -> {
            Fixture fixture = new Fixture();
            fixture.insets(fixture.dockedHeight, true);
            fixture.assertOpen(fixture.toolbarHeight + fixture.dockedHeight);

            fixture.insets(0, false);
            fixture.assertClosed();
            fixture.insets(0, false);
            fixture.assertClosed();
        });
    }

    @Test public void hiddenInsetsDuringTransitionAreReconciledBeforeAnyFallback() throws Exception {
        onMain(() -> {
            Fixture fixture = new Fixture();
            fixture.insets(fixture.dockedHeight, true);
            int token = field("revision").getInt(fixture.keyboard);
            field("transition").set(fixture.keyboard, new CancellationSignal());

            // Repeat the terminal delivery to exercise inset deduplication, too.
            fixture.insets(0, false);
            fixture.insets(0, false);
            Method finish = RemoteKeyboard.class.getDeclaredMethod("finishImeTransition", int.class);
            finish.setAccessible(true);
            // Finish and cancellation both use this path; false forbids the show fallback.
            assertEquals(Boolean.FALSE, finish.invoke(fixture.keyboard, token));
            assertNull(field("transition").get(fixture.keyboard));
            fixture.assertClosed();
        });
    }

    @Test public void visibleFloatingImeWithZeroInsetKeepsEditorActive() throws Exception {
        onMain(() -> {
            Fixture fixture = new Fixture();
            fixture.insets(fixture.dockedHeight, true);
            fixture.insets(0, true);
            fixture.assertOpen(fixture.toolbarHeight);

            fixture.insets(0, false);
            fixture.assertClosed();
        });
    }

    private static Field field(String name) throws ReflectiveOperationException {
        Field field = RemoteKeyboard.class.getDeclaredField(name);
        field.setAccessible(true);
        return field;
    }

    private interface Checked { void run() throws Exception; }
    private static void onMain(Checked action) throws Exception {
        FutureTask<Void> task = new FutureTask<>(() -> { action.run(); return null; });
        InstrumentationRegistry.getInstrumentation().runOnMainSync(task);
        task.get();
    }

    private static final class Fixture {
        final FrameLayout root;
        final SessionControls controls;
        final RemoteKeyboard keyboard;
        final int toolbarHeight, dockedHeight, navigationBottom;
        private final int width, height;
        private int obstruction;

        Fixture() throws ReflectiveOperationException {
            Context context = new ContextThemeWrapper(
                InstrumentationRegistry.getInstrumentation().getTargetContext(), R.style.AppTheme);
            MobileUi ui = new MobileUi(context);
            toolbarHeight = ui.dp(44);
            dockedHeight = ui.dp(240);
            navigationBottom = ui.dp(24);
            width = ui.dp(720);
            height = ui.dp(580);
            root = new FrameLayout(context);
            root.setFocusableInTouchMode(true);
            controls = new SessionControls(context, ui, value -> obstruction = value, new UnusedActions());
            root.addView(controls, new FrameLayout.LayoutParams(-1, -1));
            keyboard = (RemoteKeyboard) field("keyboard", SessionControls.class).get(controls);
            keyboard.open();
            layout();
            // The detached hierarchy leaves the posted show request queued; start the real editor
            // explicitly to establish focus without opening a platform keyboard.
            keyboard.editor.start();
            assertSame(keyboard.editor, root.findFocus());
            assertTrue(keyboard.editor.isAcceptingInput());
        }

        void insets(int height, boolean visible) {
            controls.keyboardInsets(height, visible, navigationBottom);
            layout();
        }

        void assertOpen(int expectedObstruction) {
            assertTrue(keyboard.isOpen());
            assertTrue(keyboard.editor.isAcceptingInput());
            assertSame(keyboard.editor, root.findFocus());
            assertEquals(expectedObstruction, obstruction);
        }

        void assertClosed() {
            layout();
            assertFalse(keyboard.isOpen());
            assertEquals(View.GONE, keyboard.getVisibility());
            assertFalse(keyboard.editor.isAcceptingInput());
            assertNotSame(keyboard.editor, root.findFocus());
            assertEquals(0, keyboard.bottomInset());
            assertEquals(0, obstruction);
        }

        private void layout() {
            root.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY));
            root.layout(0, 0, width, height);
        }
    }

    private static Field field(String name, Class<?> owner) throws ReflectiveOperationException {
        Field field = owner.getDeclaredField(name);
        field.setAccessible(true);
        return field;
    }

    private static final class UnusedActions implements SessionControls.Actions {
        public void disconnect() { }
        public void display() { }
        public void clipboard() { }
        public void key(int code) { }
        public void chord(int code, int[] modifiers) { }
        public void shortcut(int code) { }
        public void text(String value) { }
        public void mute() { }
        public void mouse() { }
        public void virtualMouse() { }
        public boolean autoRotate() { return false; }
        public void setAutoRotate(boolean enabled) { }
        public void videoSettings(int field, int value) { }
        public void retryVideoSettings() { }
        public void sendFile() { }
        public void saveFile(File file) { }
        public void secureAttention() { }
    }
}
