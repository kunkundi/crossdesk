package cn.crossdesk.mobile;

/** 独立跟踪轻点资格，取消后必须等下一段触摸才能重新识别。 */
final class TwoFingerTap {
    static final long DOWN_GAP_MS = 150;
    static final long DURATION_MS = 250;
    private final float slop;
    private final int[] ids = {-1, -1};
    private final float[] startX = new float[2], startY = new float[2];
    private long started;
    private int fingers, remaining;
    private boolean eligible;
    private float centerX, centerY;

    TwoFingerTap(float slop) { this.slop = slop; }

    void begin(int id, float x, float y, long time) {
        cancel();
        eligible = true;
        started = time;
        fingers = remaining = 1;
        ids[0] = id;
        ids[1] = -1;
        startX[0] = x;
        startY[0] = y;
    }

    void add(int id, float x, float y, float firstX, float firstY, long time) {
        if (!eligible) return;
        // 一指抬起后再次落指同样结束资格，避免把多段动作拼成一次轻点。
        if (fingers != 1 || remaining != 1 || id == ids[0]
                || time - started > DOWN_GAP_MS) {
            cancel();
            return;
        }
        move(ids[0], firstX, firstY, time);
        if (!eligible) return;
        ids[1] = id;
        startX[1] = x;
        startY[1] = y;
        centerX = (firstX + x) / 2;
        centerY = (firstY + y) / 2;
        fingers = remaining = 2;
    }

    void move(int id, float x, float y, long time) {
        if (!eligible) return;
        int index = indexOf(id);
        if (index < 0 || time < started || time - started > DURATION_MS
                || !Float.isFinite(x) || !Float.isFinite(y)
                || Math.hypot(x - startX[index], y - startY[index]) > slop) cancel();
    }

    boolean lift(int id, float x, float y, long time) {
        move(id, x, y, time);
        if (!eligible) return false;
        ids[indexOf(id)] = -1;
        remaining--;
        if (remaining != 0) return false;
        boolean tapped = fingers == 2;
        cancel();
        return tapped;
    }

    float centerX() { return centerX; }
    float centerY() { return centerY; }
    boolean isEligible() { return eligible; }
    void cancel() { eligible = false; }

    private int indexOf(int id) {
        if (ids[0] == id) return 0;
        return ids[1] == id ? 1 : -1;
    }
}
