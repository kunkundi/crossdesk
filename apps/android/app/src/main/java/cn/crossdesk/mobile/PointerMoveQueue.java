package cn.crossdesk.mobile;

import java.util.concurrent.Executor;

/** Keeps the latest unsent pointer position without reordering other session tasks. */
final class PointerMoveQueue {
    private final Executor executor;
    private final RemoteMouseInput.Sender sender;
    private Move pending;

    PointerMoveQueue(Executor executor, RemoteMouseInput.Sender sender) {
        this.executor = executor;
        this.sender = sender;
    }

    synchronized void move(float x, float y) {
        if (pending != null) {
            pending.x = x;
            pending.y = y;
            return;
        }
        Move move = new Move(x, y);
        pending = move;
        executor.execute(move);
    }

    synchronized void execute(Runnable task) {
        finishMoves();
        executor.execute(task);
    }

    synchronized void finishMoves() { pending = null; }

    private final class Move implements Runnable {
        float x, y;

        Move(float x, float y) { this.x = x; this.y = y; }

        @Override public void run() {
            synchronized (PointerMoveQueue.this) {
                if (pending == this) pending = null;
            }
            sender.send(x, y, 0, 0);
        }
    }
}
