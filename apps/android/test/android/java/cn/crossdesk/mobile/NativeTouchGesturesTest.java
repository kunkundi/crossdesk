package cn.crossdesk.mobile;

import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.MotionEvent;

import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;

import org.junit.After;
import org.junit.Test;
import org.junit.runner.RunWith;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

import static android.view.MotionEvent.*;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class NativeTouchGesturesTest {
    private static final float EPSILON = .001f;
    private final Stroke stroke = new Stroke();

    @After public void reset() throws Exception { main(stroke.gestures::cancel); }

    @Test public void tapWaitsForFinalUpAndUsesFirstLiftMidpointWithReorderedIds() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(pointer(ACTION_POINTER_DOWN, 0), 89, b(150, 100), a(101, 101));
            stroke.send(ACTION_MOVE, 94, b(151, 100), a(99, 98));
            stroke.send(pointer(ACTION_POINTER_UP, 1), 100, a(102, 101), b(149, 103));
            stroke.assertRaw();
            assertTrue(stroke.clicks.isEmpty());
            stroke.send(ACTION_MOVE, 130, a(104, 101));
            stroke.send(ACTION_UP, 250, a(106, 101));
            stroke.assertOnlyClicks(1);
            assertArrayEquals(new float[]{125.5f, 102}, stroke.clicks.get(0), EPSILON);
        });
    }

    @Test public void singleUpFlushesTheOriginalDownAndSmallMoveInOrder() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.batchMove(10, new Point[]{a(102, 102)}, 12, a(104, 102));
            stroke.assertRaw();
            stroke.send(ACTION_UP, 30, a(104, 102));
            stroke.assertRaw(ACTION_DOWN, ACTION_MOVE, ACTION_UP);
            assertEquals(Arrays.asList(0L, 12L, 30L), stroke.rawTimes);
            assertEquals(Arrays.asList(0, 1, 0), stroke.rawHistories);
            stroke.assertNoLocal();
        });
    }

    @Test public void oneFingerSlopCommitCannotBeTakenOverEvenBeforeDeadline() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.batchMove(10, new Point[]{a(110, 100)}, 12, a(104, 100));
            stroke.assertRaw(ACTION_DOWN, ACTION_MOVE);
            stroke.send(pointer(ACTION_POINTER_DOWN, 0), 20, b(150, 100), a(105, 100));
            stroke.send(pointer(ACTION_POINTER_UP, 1), 30, a(105, 100), b(150, 100));
            stroke.send(ACTION_UP, 35, a(105, 100));
            stroke.assertRaw(ACTION_DOWN, ACTION_MOVE, ACTION_POINTER_DOWN, ACTION_POINTER_UP, ACTION_UP);
            assertEquals(Arrays.asList(0, 0, 0, 1, 0), stroke.rawIndices);
            stroke.assertNoLocal();
        });
    }

    @Test public void eventTimeDeadlineCommitsEvenBeforeHandlerCanRun() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 90, a(100, 100), b(150, 100));
            stroke.send(pointer(ACTION_POINTER_UP, 1), 120, a(100, 100), b(150, 100));
            stroke.send(ACTION_UP, 130, a(100, 100));
            stroke.assertRaw(ACTION_DOWN, ACTION_POINTER_DOWN, ACTION_POINTER_UP, ACTION_UP);
            stroke.assertNoLocal();
        });
    }

    @Test public void handlerCommitsAStationaryDownAndSubsequentFingerStaysRaw() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.assertRaw();
        });
        assertTrue("pending DOWN was not flushed", stroke.rawArrival.await(3, TimeUnit.SECONDS));
        main(() -> {
            stroke.assertRaw(ACTION_DOWN);
            long elapsed = SystemClock.uptimeMillis() - stroke.base;
            assertTrue(elapsed >= 90);
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), elapsed, a(100, 100), b(150, 100));
            stroke.send(ACTION_CANCEL, elapsed, a(100, 100), b(150, 100));
            stroke.assertRaw(ACTION_DOWN, ACTION_POINTER_DOWN, ACTION_CANCEL);
            stroke.assertNoLocal();
        });
    }

    @Test public void cancellationBeforeFlushDropsTheStrokeAndStaleTimer() throws Exception {
        CountDownLatch deadlinePassed = new CountDownLatch(1);
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(ACTION_MOVE, 10, a(102, 100));
            stroke.gestures.cancel();
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 20, a(102, 100), b(150, 100));
            stroke.send(ACTION_UP, 35, a(102, 100));
            stroke.handler.postAtTime(deadlinePassed::countDown, stroke.base + 100);
        });
        assertTrue(deadlinePassed.await(3, TimeUnit.SECONDS));
        main(() -> {
            stroke.assertRaw();
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(ACTION_CANCEL, 10, a(100, 100));
            stroke.assertRaw();
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(ACTION_UP, 10, a(100, 100));
            stroke.assertRaw(ACTION_DOWN, ACTION_UP);
            stroke.assertNoLocal();
        });
    }

    @Test public void bothFingersMustStartInsideAndStylusCannotClaim() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(10, 100));
            stroke.assertRaw(ACTION_DOWN);
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 20, a(100, 100), b(150, 100));
            stroke.send(ACTION_CANCEL, 30, a(100, 100), b(150, 100));
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 20, a(100, 100), b(10, 100));
            stroke.send(ACTION_CANCEL, 30, a(100, 100), b(10, 100));
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            Point stylus = new Point(11, 150, 100, TOOL_TYPE_STYLUS);
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 20, a(100, 100), stylus);
            stroke.send(ACTION_CANCEL, 30, a(100, 100), stylus);
            stroke.assertRaw(ACTION_DOWN, ACTION_POINTER_DOWN, ACTION_CANCEL,
                    ACTION_DOWN, ACTION_POINTER_DOWN, ACTION_CANCEL, ACTION_DOWN, ACTION_POINTER_DOWN, ACTION_CANCEL);
            stroke.assertNoLocal();
        });
    }

    @Test public void pointerDownCanRevealThatTheFirstFingerAlreadyMovedTooFarOrLeftThePicture() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 20, a(109, 100), b(160, 100));
            stroke.send(ACTION_CANCEL, 30, a(109, 100), b(160, 100));
            stroke.send(ACTION_DOWN, 0, a(22, 100));
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 20, a(18, 100), b(160, 100));
            stroke.send(ACTION_CANCEL, 30, a(18, 100), b(160, 100));
            stroke.assertRaw(ACTION_DOWN, ACTION_POINTER_DOWN, ACTION_CANCEL,
                    ACTION_DOWN, ACTION_POINTER_DOWN, ACTION_CANCEL);
            stroke.assertNoLocal();
        });
    }

    @Test public void thirdFingerAndReplacementAfterLiftDoNotLeakRawEventsOrClick() throws Exception {
        main(() -> {
            stroke.pair();
            Point third = new Point(13, 180, 100, TOOL_TYPE_FINGER);
            stroke.send(pointer(ACTION_POINTER_DOWN, 2), 40, a(100, 100), b(160, 100), third);
            stroke.send(pointer(ACTION_POINTER_UP, 2), 60, a(100, 100), b(160, 100), third);
            stroke.endPair(80);
            stroke.pair();
            stroke.send(pointer(ACTION_POINTER_UP, 1), 40, a(100, 100), b(160, 100));
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 60, a(100, 100), third);
            stroke.send(pointer(ACTION_POINTER_UP, 1), 80, a(100, 100), third);
            stroke.send(ACTION_UP, 100, a(100, 100));
            stroke.assertRaw();
            stroke.assertNoLocal();
        });
    }

    @Test public void claimedCancelMixedToolAndBadGeometryInvalidateTheTap() throws Exception {
        main(() -> {
            stroke.pair();
            stroke.send(pointer(ACTION_POINTER_UP, 1), 50, a(100, 100), b(160, 100));
            stroke.sendWithFlags(ACTION_UP, 65, FLAG_CANCELED, a(100, 100));
            stroke.pair();
            stroke.send(ACTION_CANCEL, 35, a(100, 100), b(160, 100));
            stroke.endPair(65);
            stroke.pair();
            stroke.send(ACTION_MOVE, 35, a(100, 100), new Point(11, 160, 100, TOOL_TYPE_STYLUS));
            stroke.endPair(65);
            stroke.pair();
            stroke.send(ACTION_MOVE, 35, a(Float.NaN, 100), b(160, 100));
            stroke.endPair(65);
            stroke.assertRaw();
            stroke.assertNoLocal();
        });
    }

    @Test public void batchedExcursionLiftPositionsAndOvertimeInvalidateTheTap() throws Exception {
        main(() -> {
            stroke.pair();
            stroke.batchMove(30, new Point[]{a(100, 109), b(160, 100)}, 35, a(100, 100), b(160, 100));
            stroke.endPair(65);
            stroke.pair();
            stroke.send(pointer(ACTION_POINTER_UP, 1), 50, a(100, 100), b(160, 109));
            stroke.send(ACTION_UP, 65, a(100, 100));
            stroke.pair();
            stroke.send(pointer(ACTION_POINTER_UP, 1), 50, a(100, 100), b(160, 100));
            stroke.send(ACTION_UP, 65, a(100, 109));
            stroke.pair();
            stroke.endPair(251);
            stroke.assertRaw();
            stroke.assertNoLocal();
        });
    }

    @Test public void jitterNeverLocksAndReturningCentroidDoesNotEraseTravel() throws Exception {
        main(() -> {
            stroke.pair();
            stroke.send(ACTION_MOVE, 40, a(100, 107), b(160, 107));
            stroke.send(ACTION_MOVE, 55, a(100, 93), b(160, 93));
            // Net center travel is zero, but its 28 px path makes this 12 px span drift ambiguous.
            stroke.send(ACTION_MOVE, 70, a(94, 100), b(166, 100));
            stroke.assertNoLocal();
            stroke.endPair(100);
            stroke.assertOnlyClicks(1);
        });
    }

    @Test public void pinchLocksLocallyAndUsesIncrementalSpanAndCentroid() throws Exception {
        main(() -> {
            stroke.send(ACTION_DOWN, 0, a(100, 100));
            stroke.send(pointer(ACTION_POINTER_DOWN, 1), 20, a(100, 100), b(140, 100));
            stroke.send(ACTION_MOVE, 30, a(98, 100), b(142, 100));
            stroke.assertNoLocal();
            stroke.send(ACTION_MOVE, 40, a(94, 101), b(150, 101));
            stroke.send(ACTION_MOVE, 60, b(161, 108), a(91, 108));
            stroke.send(ACTION_MOVE, 75, a(101, 118), b(171, 118));
            stroke.send(pointer(ACTION_POINTER_UP, 1), 90, a(101, 118), b(171, 118));
            stroke.send(ACTION_UP, 105, a(101, 118));
            stroke.assertRaw();
            assertTrue(stroke.clicks.isEmpty());
            assertTrue(stroke.wheels.isEmpty());
            assertEquals(3, stroke.zooms.size());
            assertArrayEquals(new float[]{1.4f, 120, 100, 122, 101}, stroke.zooms.get(0), EPSILON);
            assertArrayEquals(new float[]{1.25f, 122, 101, 126, 108}, stroke.zooms.get(1), EPSILON);
            assertArrayEquals(new float[]{1, 126, 108, 136, 118}, stroke.zooms.get(2), EPSILON);
        });
    }

    @Test public void verticalWheelIgnoresSpanDriftAndOtherAxisAndKeepsSignedRemainder() throws Exception {
        main(() -> {
            stroke.pair();
            stroke.send(ACTION_MOVE, 30, a(98, 107), b(162, 107));
            stroke.assertNoLocal();
            stroke.send(ACTION_MOVE, 40, a(95, 116), b(165, 116)); // +16 px => +1 tick, +6 px
            stroke.send(ACTION_MOVE, 50, a(175, 119), b(245, 119)); // +9 px remainder, center outside picture
            assertEquals(1, stroke.wheels.size());
            stroke.send(ACTION_MOVE, 60, a(175, 122), b(245, 122)); // +12 px => +1 tick, +2 px
            stroke.send(ACTION_MOVE, 70, a(175, 113), b(245, 113)); // -7 px remainder
            assertEquals(2, stroke.wheels.size());
            stroke.send(ACTION_MOVE, 80, a(175, 109), b(245, 109)); // -11 px => -1 tick, -1 px
            stroke.send(pointer(ACTION_POINTER_UP, 1), 90, a(175, 109), b(245, 109));
            stroke.send(ACTION_UP, 100, a(175, 109));
            stroke.assertOnlyWheels(3);
            assertArrayEquals(new float[]{130, 100, 0, 1}, stroke.wheels.get(0), EPSILON);
            assertArrayEquals(new float[]{130, 100, 0, 1}, stroke.wheels.get(1), EPSILON);
            assertArrayEquals(new float[]{130, 100, 0, -1}, stroke.wheels.get(2), EPSILON);
        });
    }

    @Test public void horizontalWheelIsPositiveForFingerLeftAndNegativeForRight() throws Exception {
        main(() -> {
            stroke.pair();
            stroke.send(ACTION_MOVE, 40, a(88, 103), b(148, 103));
            stroke.send(ACTION_MOVE, 50, a(96, 124), b(156, 124));
            assertEquals(1, stroke.wheels.size());
            stroke.send(ACTION_MOVE, 60, a(100, 128), b(160, 128));
            stroke.assertOnlyWheels(2);
            assertArrayEquals(new float[]{130, 100, 1, 0}, stroke.wheels.get(0), EPSILON);
            assertArrayEquals(new float[]{130, 100, -1, 0}, stroke.wheels.get(1), EPSILON);
        });
    }

    private static void main(Runnable test) throws Exception {
        FutureTask<Void> task = new FutureTask<>(test, null);
        InstrumentationRegistry.getInstrumentation().runOnMainSync(task);
        task.get();
    }

    private static int pointer(int action, int index) { return action | (index << ACTION_POINTER_INDEX_SHIFT); }
    private static Point a(float x, float y) { return new Point(7, x, y, TOOL_TYPE_FINGER); }
    private static Point b(float x, float y) { return new Point(11, x, y, TOOL_TYPE_FINGER); }

    private static final class Point {
        final int id, tool;
        final float x, y;
        Point(int id, float x, float y, int tool) { this.id = id; this.x = x; this.y = y; this.tool = tool; }
    }

    private static final class Stroke implements NativeTouchGestures.Output {
        final Handler handler = new Handler(Looper.getMainLooper());
        final NativeTouchGestures gestures = new NativeTouchGestures(handler, 8, 10, this);
        final CountDownLatch rawArrival = new CountDownLatch(1);
        final List<Integer> rawActions = new ArrayList<>(), rawIndices = new ArrayList<>(), rawHistories = new ArrayList<>();
        final List<Long> rawTimes = new ArrayList<>();
        final List<float[]> clicks = new ArrayList<>(), wheels = new ArrayList<>(), zooms = new ArrayList<>();
        long base;

        void pair() {
            send(ACTION_DOWN, 0, a(100, 100));
            send(pointer(ACTION_POINTER_DOWN, 1), 20, a(100, 100), b(160, 100));
        }
        void endPair(long finalTime) {
            send(pointer(ACTION_POINTER_UP, 1), finalTime - 10, a(100, 100), b(160, 100));
            send(ACTION_UP, finalTime, a(100, 100));
        }
        void send(int action, long time, Point... points) { sendWithFlags(action, time, 0, points); }
        void sendWithFlags(int action, long time, int flags, Point... points) {
            if (action == ACTION_DOWN) base = SystemClock.uptimeMillis();
            MotionEvent event = obtain(action, time, flags, points);
            try { gestures.onTouch(event); }
            finally { event.recycle(); }
        }
        void batchMove(long historicalTime, Point[] historical, long time, Point... current) {
            MotionEvent event = obtain(ACTION_MOVE, historicalTime, 0, historical);
            try {
                event.addBatch(base + time, coordinates(current), 0);
                gestures.onTouch(event);
            } finally { event.recycle(); }
        }
        private MotionEvent obtain(int action, long time, int flags, Point[] points) {
            PointerProperties[] properties = new PointerProperties[points.length];
            for (int i = 0; i < points.length; i++) {
                properties[i] = new PointerProperties();
                properties[i].id = points[i].id;
                properties[i].toolType = points[i].tool;
            }
            return MotionEvent.obtain(base, base + time, action, points.length, properties, coordinates(points),
                    0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, flags);
        }
        private PointerCoords[] coordinates(Point[] points) {
            PointerCoords[] coords = new PointerCoords[points.length];
            for (int i = 0; i < points.length; i++) {
                coords[i] = new PointerCoords();
                coords[i].x = points[i].x;
                coords[i].y = points[i].y;
                coords[i].pressure = coords[i].size = 1;
            }
            return coords;
        }
        @Override public boolean contains(float x, float y) { return x >= 20 && y >= 20 && x < 200 && y < 200; }
        @Override public void passthrough(MotionEvent event) {
            rawActions.add(event.getActionMasked());
            rawIndices.add(event.getActionIndex());
            rawTimes.add(event.getEventTime() - base);
            rawHistories.add(event.getHistorySize());
            rawArrival.countDown();
        }
        @Override public void secondaryClick(float x, float y) { clicks.add(new float[]{x, y}); }
        @Override public void scroll(float x, float y, int horizontal, int vertical) {
            wheels.add(new float[]{x, y, horizontal, vertical});
        }
        @Override public void zoom(float scale, float previousX, float previousY, float currentX, float currentY) {
            zooms.add(new float[]{scale, previousX, previousY, currentX, currentY});
        }
        void assertRaw(Integer... actions) { assertEquals(Arrays.asList(actions), rawActions); }
        void assertNoLocal() { assertTrue(clicks.isEmpty()); assertTrue(wheels.isEmpty()); assertTrue(zooms.isEmpty()); }
        void assertOnlyClicks(int count) {
            assertRaw();
            assertEquals(count, clicks.size());
            assertTrue(wheels.isEmpty());
            assertTrue(zooms.isEmpty());
        }
        void assertOnlyWheels(int count) {
            assertRaw();
            assertEquals(count, wheels.size());
            assertTrue(clicks.isEmpty());
            assertTrue(zooms.isEmpty());
        }
    }
}
