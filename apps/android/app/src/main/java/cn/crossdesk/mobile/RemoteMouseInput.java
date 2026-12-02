package cn.crossdesk.mobile;

/** Shared button ownership and cursor position for the video surface and mouse bar. */
final class RemoteMouseInput {
    interface Sender { void send(float x, float y, int flag, int wheel); }
    interface RelativeMotion { void move(float dx, float dy); }
    RelativeMotion relativeMotion;
    private final Sender sender;
    private float x = .5f, y = .5f;
    private float wheelX, wheelY;
    private boolean gestureLeft, virtualLeft, virtualRight;
    private int hardwareButtons;
    private long revision;
    Runnable didCancel, aimVirtualPointer;
    float viewportWidth, viewportHeight;

    RemoteMouseInput(Sender sender) { this.sender = sender; }
    boolean hasVirtualButton() { return virtualLeft || virtualRight; }
    long revision() { return revision; }
    private int buttons() {
        return hardwareButtons | (gestureLeft || virtualLeft ? 1 : 0) | (virtualRight ? 2 : 0);
    }
    private void sendChanges(int previous) {
        int current = buttons();
        for (int i = 0; i < 3; i++) {
            int bit = 1 << i;
            if (((previous ^ current) & bit) != 0) send(2 * i + ((current & bit) != 0 ? 1 : 2), 0);
        }
    }
    void hardwareButtons(int mask) {
        int previous = buttons();
        hardwareButtons = mask & 7;
        sendChanges(previous);
    }
    void move(float x, float y) {
        this.x = Math.max(0, Math.min(1, x)); this.y = Math.max(0, Math.min(1, y));
        send(0, 0);
    }
    void drag(float dx, float dy) {
        if (!hasVirtualButton() || viewportWidth <= 0 || viewportHeight <= 0) return;
        if (relativeMotion != null) relativeMotion.move(dx, dy);
        else move(x + dx / viewportWidth, y + dy / viewportHeight);
    }
    void gestureLeft(boolean down) {
        if (down && hasVirtualButton()) return;
        if (gestureLeft == down) return;
        int previous = buttons();
        gestureLeft = down;
        sendChanges(previous);
    }
    void click(int down, int up) {
        if (hasVirtualButton() || (buttons() & (1 << ((down - 1) / 2))) != 0) return;
        send(down, 0); send(up, 0);
    }
    void virtualButton(boolean left, boolean down) {
        if ((left ? virtualLeft : virtualRight) == down) return;
        if (down) {
            gestureLeft(false);
            revision++;
        }
        if (aimVirtualPointer != null) aimVirtualPointer.run();
        int previous = buttons();
        if (left) virtualLeft = down; else virtualRight = down;
        sendChanges(previous);
    }
    void scroll(int direction) {
        if (direction == 0) return;
        if (aimVirtualPointer != null) aimVirtualPointer.run();
        send(7, direction > 0 ? 1 : -1);
    }
    void hardwareScroll(float dx, float dy) {
        if (!Float.isFinite(dx)) dx = 0;
        if (!Float.isFinite(dy)) dy = 0;
        wheelX += dx;
        wheelY += dy;
        int horizontal = wheelSteps(wheelX, dx);
        int vertical = wheelSteps(wheelY, dy);
        wheelX -= horizontal;
        wheelY -= vertical;
        if (horizontal != 0) send(8, horizontal);
        if (vertical != 0) send(7, vertical);
    }
    private static int wheelSteps(float distance, float delta) {
        // A hardware detent already represents an exact number of steps.
        int whole = (int) delta;
        if (delta == whole) return whole;
        // Send the first tick at half a step and keep the signed remainder.
        // Only the direction of the new scroll input can produce a tick.
        int nearest = (int) (distance + Math.copySign(.5f, distance));
        return Math.signum(nearest) == Math.signum(delta) ? nearest : 0;
    }
    void releaseAll() {
        wheelX = wheelY = 0;
        hardwareButtons(0);
        gestureLeft(false);
        virtualButton(true, false);
        virtualButton(false, false);
        revision++;
        if (didCancel != null) didCancel.run();
    }
    private void send(int flag, int wheel) { sender.send(x, y, flag, wheel); }
}
