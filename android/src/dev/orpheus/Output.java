package dev.orpheus;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTimestamp;
import android.media.AudioTrack;
import android.os.Build;

import java.nio.ByteBuffer;

/** The tablet's speaker, and the numbers the laptop needs to stay in step with it. */
final class Output {
    private static final int MAX_BUFFER_FRAMES = Protocol.RATE / 4;
    private static final int GROW_FRAMES = Protocol.RATE / 100;
    private static final long SETTLE_NANOS = 500_000_000L;

    private final AudioTimestamp timestamp = new AudioTimestamp();

    private AudioTrack track;
    private int targetFrames;

    private boolean playing;
    private int epoch;
    private long startedAt;
    private long playedBefore; // by earlier tracks in this epoch
    private long writtenToTrack;
    private int underrunsAtStart;
    private int underrunsSeen;

    Output(int targetFrames) {
        this.targetFrames = Math.max(GROW_FRAMES, Math.min(targetFrames, MAX_BUFFER_FRAMES));
    }

    /** One reading of the output, taken by {@link #sample}. */
    static final class Status {
        int epoch;
        int targetFrames;
        long playedFrames;
        int outputFrames;
        int underruns;
    }

    synchronized void start(int newEpoch) {
        if (track == null) {
            track = open();
        } else {
            track.pause();
            track.flush();
        }
        epoch = newEpoch;
        playedBefore = 0;
        begin();
        playing = true;
    }

    private void begin() {
        applyBufferSize();
        writtenToTrack = 0;
        underrunsAtStart = underrunCount();
        underrunsSeen = 0;
        startedAt = System.nanoTime();
        track.play();
    }

    /** Blocks until the frames are in the track, which is what paces the reader. */
    void write(ByteBuffer frames) {
        while (frames.hasRemaining()) {
            AudioTrack current;
            synchronized (this) {
                if (!playing) {
                    return;
                }
                current = track;
            }
            int written = current.write(frames, frames.remaining(), AudioTrack.WRITE_BLOCKING);
            if (written == AudioTrack.ERROR_DEAD_OBJECT) {
                reopen();
            } else if (written < 0) {
                throw new IllegalStateException("AudioTrack.write failed: " + written);
            } else {
                synchronized (this) {
                    writtenToTrack += written / Protocol.FRAME_SIZE;
                }
            }
        }
    }

    /** What is already buffered still plays out. */
    synchronized void stop() {
        if (playing) {
            playing = false;
            track.stop();
        }
    }

    synchronized void release() {
        playing = false;
        if (track != null) {
            track.release();
            track = null;
        }
    }

    /** Returns false while nothing is playing. */
    synchronized boolean sample(Status status) {
        if (!playing) {
            return false;
        }
        // The counter is an unsigned 32 bit value: 24 hours at 48 kHz.
        long head = track.getPlaybackHeadPosition() & 0xffffffffL;
        long now = System.nanoTime();

        int underruns = underrunCount() - underrunsAtStart;
        if (underruns > underrunsSeen) {
            underrunsSeen = underruns;
            // The buffer starts out empty, so the first moments do not count.
            if (now - startedAt > SETTLE_NANOS && targetFrames < MAX_BUFFER_FRAMES) {
                targetFrames = Math.min(targetFrames + GROW_FRAMES, MAX_BUFFER_FRAMES);
                applyBufferSize();
            }
        }

        status.epoch = epoch;
        status.targetFrames = targetFrames;
        status.playedFrames = playedBefore + head;
        status.outputFrames = 0;
        status.underruns = underruns;
        if (track.getTimestamp(timestamp)) {
            long heard =
                    timestamp.framePosition
                            + (now - timestamp.nanoTime) * Protocol.RATE / 1_000_000_000L;
            status.outputFrames = (int) Math.max(0, Math.min(head - heard, Protocol.RATE));
        }
        return true;
    }

    /** The audio server restarted, or the output went away. */
    private synchronized void reopen() {
        if (!playing) {
            return;
        }
        playedBefore += writtenToTrack;
        track.release();
        track = open();
        begin();
    }

    private void applyBufferSize() {
        if (Build.VERSION.SDK_INT >= 24) {
            track.setBufferSizeInFrames(targetFrames);
        }
    }

    private int underrunCount() {
        return Build.VERSION.SDK_INT >= 24 ? track.getUnderrunCount() : 0;
    }

    private AudioTrack open() {
        int encoding = AudioFormat.ENCODING_PCM_FLOAT;
        int channels = AudioFormat.CHANNEL_OUT_STEREO;
        int smallest = AudioTrack.getMinBufferSize(Protocol.RATE, channels, encoding);
        // Before Android 7 the buffer cannot be resized, so it has to start at its working size.
        int frames = Build.VERSION.SDK_INT >= 24 ? MAX_BUFFER_FRAMES : targetFrames;

        AudioAttributes.Builder attributes =
                new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC);
        if (Build.VERSION.SDK_INT == 24 || Build.VERSION.SDK_INT == 25) {
            attributes.setFlags(AudioAttributes.FLAG_LOW_LATENCY); // later the performance mode
        }

        AudioTrack.Builder builder =
                new AudioTrack.Builder()
                        .setAudioAttributes(attributes.build())
                        .setAudioFormat(
                                new AudioFormat.Builder()
                                        .setSampleRate(Protocol.RATE)
                                        .setChannelMask(channels)
                                        .setEncoding(encoding)
                                        .build())
                        .setTransferMode(AudioTrack.MODE_STREAM)
                        .setBufferSizeInBytes(Math.max(smallest, frames * Protocol.FRAME_SIZE));
        if (Build.VERSION.SDK_INT >= 26) {
            builder.setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY);
        }
        AudioTrack opened = builder.build();
        if (opened.getState() != AudioTrack.STATE_INITIALIZED) {
            throw new IllegalStateException("AudioTrack did not initialise");
        }
        return opened;
    }
}
