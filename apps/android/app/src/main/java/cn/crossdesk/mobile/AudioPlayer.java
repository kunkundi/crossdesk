package cn.crossdesk.mobile;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.Build;
import android.os.Process;

import java.util.ArrayDeque;
import java.util.concurrent.TimeUnit;

final class AudioPlayer implements AutoCloseable {
    private static final int SAMPLE_RATE = 48_000;
    private static final int BYTES_PER_FRAME = 2 * Short.BYTES;
    private static final int START_FRAMES = SAMPLE_RATE * 40 / 1000;
    private static final int MAX_QUEUED_BYTES = SAMPLE_RATE * BYTES_PER_FRAME / 5;
    private final ArrayDeque<byte[]> queue = new ArrayDeque<>();
    private int queuedBytes;
    private boolean enabled;
    private volatile boolean closed;
    private volatile long generation;
    private final Thread thread = new Thread(this::play, "CrossDesk audio");

    AudioPlayer(boolean enabled) {
        this.enabled = enabled;
        thread.start();
    }

    synchronized void offer(byte[] pcm) {
        if (!enabled || closed || pcm == null || pcm.length == 0 ||
                pcm.length % BYTES_PER_FRAME != 0 || pcm.length > MAX_QUEUED_BYTES) return;
        while (queuedBytes + pcm.length > MAX_QUEUED_BYTES) queuedBytes -= queue.removeFirst().length;
        queue.addLast(pcm);
        queuedBytes += pcm.length;
        notifyAll();
    }

    synchronized boolean isEnabled() { return enabled; }

    synchronized void setEnabled(boolean value) {
        if (enabled == value || closed) return;
        enabled = value;
        if (!value) invalidate();
    }

    // Called under this player's monitor. Wake the writer even when no more PCM arrives.
    private void invalidate() {
        generation++;
        queue.clear();
        queuedBytes = 0;
        notifyAll();
    }

    private static AudioTrack createTrack() {
        int minimum = AudioTrack.getMinBufferSize(SAMPLE_RATE, AudioFormat.CHANNEL_OUT_STEREO,
                AudioFormat.ENCODING_PCM_16BIT);
        return new AudioTrack.Builder()
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build())
                .setAudioFormat(new AudioFormat.Builder().setSampleRate(SAMPLE_RATE)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                .setBufferSizeInBytes(Math.max(minimum, START_FRAMES * BYTES_PER_FRAME))
                .setTransferMode(AudioTrack.MODE_STREAM).build();
    }

    private synchronized byte[] take(long current, boolean playing) throws InterruptedException {
        // After a quiet gap, stop() drains even a short clip below the track's start threshold.
        long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(60);
        while (!closed && current == generation && queue.isEmpty()) {
            if (playing) {
                long remaining = deadline - System.nanoTime();
                if (remaining <= 0) return null;
                TimeUnit.NANOSECONDS.timedWait(this, remaining);
            } else {
                wait();
            }
        }
        if (closed || current != generation) return null;
        byte[] data = queue.removeFirst();
        queuedBytes -= data.length;
        return data;
    }

    private void play() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO);
        AudioTrack track = null;
        try {
            track = createTrack();
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                track.setStartThresholdInFrames(START_FRAMES);
            }
            long current = 0;
            boolean playing = false;
            while (true) {
                byte[] data = take(current, playing);
                if (closed || current != generation) {
                    track.pause();
                    track.flush();
                    if (closed) break;
                    playing = false;
                    current = generation;
                    continue;
                }
                if (data == null) {
                    track.stop();
                    playing = false;
                    continue;
                }
                if (!playing) {
                    track.play();
                    playing = true;
                }
                int offset = 0;
                boolean failed = false;
                while (offset < data.length && current == generation) {
                    int written = track.write(data, offset, data.length - offset, AudioTrack.WRITE_NON_BLOCKING);
                    if (written < 0) {
                        failed = true;
                        break;
                    }
                    if (written == 0) {
                        synchronized (this) {
                            if (current == generation) wait(5);
                        }
                    }
                    offset += written;
                }
                if (failed) break;
            }
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        } catch (RuntimeException | LinkageError ignored) {
            // An unavailable output must not end the remote session.
        } finally {
            if (track != null) {
                try {
                    track.release();
                } catch (RuntimeException ignored) {
                }
            }
        }
    }

    @Override public synchronized void close() {
        closed = true;
        invalidate();
    }
}
