package cn.crossdesk.mobile;

/**
 * Camera-sharing request state machine. Kept free of Android types so the
 * lifecycle rules (default off, stale request ids ignored, any stop clears the
 * request) are unit-testable on a host JVM.
 */
final class CameraShareState {
    enum Phase { OFF, REQUESTING, WAITING_CAPTURE, SHARING }

    private long request;
    private long nextRequest;
    private Phase phase = Phase.OFF;

    synchronized long begin(boolean allowed) {
        if (!allowed) return 0;
        nextRequest = nextRequest % 0xffffffffL + 1;
        request = nextRequest;
        phase = Phase.REQUESTING;
        return request;
    }

    synchronized long request() { return request; }

    synchronized boolean pending() { return request != 0; }

    synchronized boolean matches(long id) { return id != 0 && id == request; }

    synchronized boolean sharing() { return phase == Phase.SHARING; }

    synchronized Phase phase() { return phase; }

    /** Applies a native camera event; stale request ids are ignored. */
    synchronized boolean event(long id, boolean capturing, boolean sharing) {
        if (id == 0 || id != request) return false;
        if (sharing && capturing) {
            phase = Phase.SHARING;
            return true;
        }
        if (capturing) {
            if (phase != Phase.SHARING) phase = Phase.WAITING_CAPTURE;
            return true;
        }
        request = 0;
        phase = Phase.OFF;
        return true;
    }

    /** Clears the active request and returns its id, or 0 when already off. */
    synchronized long stop() {
        final long previous = request;
        request = 0;
        phase = Phase.OFF;
        return previous;
    }
}
