package cn.crossdesk.mobile;

import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Single UI-thread scheduler. Each held key gets its own native input slot. Native GameInput
 * reference counts shared keys, including the WASD stick.
 */
final class KeyRunner {
    static final int HOLD = 0, LOCK = 1, REPEAT = 2, SEQUENCE = 3, FOLDER = 4;
    static final int WHEEL_UP = -4, WHEEL_DOWN = -5;

    interface Output {
        void edge(int slot, int code, boolean down);

        void schedule(Runnable task, int delay);

        void cancel(Runnable task);

        boolean enabled();

        void refresh();
    }

    private final Output out;
    private final Map<Integer, Run> running = new LinkedHashMap<>();

    KeyRunner(Output output) {
        out = output;
    }

    boolean active(int id) {
        return running.containsKey(id);
    }

    void press(int id, int mode, int[][] steps, int duration, int interval) {
        if (active(id)) {
            stop(id);
            if (mode == LOCK || mode == SEQUENCE) return;
        }
        if (!out.enabled() || mode == FOLDER || steps.length == 0) return;
        Run run = new Run(id, mode, steps, duration, interval);
        running.put(id, run);
        run.run();
    }

    void lift(int id) {
        Run run = running.get(id);
        if (run != null && run.mode != LOCK && run.mode != SEQUENCE) stop(id);
    }

    private void stop(int id) {
        Run run = running.remove(id);
        if (run == null) return;
        out.cancel(run);
        run.up();
        out.refresh();
    }

    void clear() {
        for (Integer id : running.keySet().toArray(new Integer[0])) stop(id);
    }

    private final class Run implements Runnable {
        final int id, mode, duration, interval;
        final int[][] steps;
        int step;
        boolean held;

        Run(int id, int mode, int[][] steps, int duration, int interval) {
            this.id = id;
            this.mode = mode;
            this.steps = steps;
            this.duration = duration;
            this.interval = interval;
        }

        void up() {
            if (!held) return;
            held = false;
            int[] chord = steps[step];
            for (int i = chord.length - 1; i >= 0; i--)
                if (chord[i] >= -3) out.edge(id * 8 + i, chord[i], false);
        }

        @Override
        public void run() {
            if (running.get(id) != this) return;
            if (!out.enabled()) {
                clear();
                return;
            }
            if (!held) {
                int[] chord = steps[step];
                for (int i = 0; i < chord.length; i++) out.edge(id * 8 + i, chord[i], true);
                held = true;
                out.refresh();
                if (mode == REPEAT || mode == SEQUENCE) out.schedule(this, duration);
            } else {
                up();
                if (mode == SEQUENCE && ++step == steps.length) {
                    stop(id);
                    return;
                }
                out.schedule(this, interval);
            }
        }
    }
}
