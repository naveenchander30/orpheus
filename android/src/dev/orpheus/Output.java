package dev.orpheus;

import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioTimestamp;
import android.media.AudioTrack;
import android.os.Build;

import java.nio.ByteBuffer;

/** The tablet's speaker, and the numbers the laptop needs to stay in step with it. */
final class Output {
    private static final int MAX_BUFFER_FRAMES = Protocol.RATE / 4;
    private static final int GROW_FRAMES = Protocol.RATE / 100;

    private final AudioTimestamp timestamp = new AudioTimestamp();
    private final ByteBuffer silence =
            ByteBuffer.allocateDirect(MAX_BUFFER_FRAMES * Protocol.FRAME_SIZE);

    private AudioTrack track;
    private int targetFrames;

    private boolean playing;
    private int epoch;
    private boolean awake; // the speaker has started
    private boolean heard; // the laptop has sent something
    private long playedBefore; // by earlier tracks in this epoch
    private long writtenToTrack;
    private long primed; // silence that this track started with
    private int underrunsAtStart;
    private int underrunsSeen;

    Output(int targetFrames) {
        this.targetFrames = Math.max(GROW_FRAMES, Math.min(targetFrames, MAX_BUFFER_FRAMES));
    }

    /** One reading of the output, taken by {@link #sample}. */
    static final class Status {
        int epoch;
        int targetFrames;
        long playedFrames; // negative while the silence before the music is playing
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
        awake = false;
        heard = false;
        writtenToTrack = 0;
        underrunsSeen = 0;
        track.play();
        // A track only starts once its buffer is full, and then a sleeping speaker takes a while
        // to wake up. Let that happen to silence, so that the laptop can wait with the music.
        primed = 0;
        int written;
        do {
            silence.clear();
            written = track.write(silence, silence.capacity(), AudioTrack.WRITE_NON_BLOCKING);
            primed += Math.max(written, 0) / Protocol.FRAME_SIZE;
        } while (written > 0);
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
                if (!heard) {
                    // Nobody hears it when the silence before the music has a gap.
                    heard = true;
                    underrunsAtStart = underrunCount();
                }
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

    /** Whether the speaker is about to start, which is worth looking at more often. */
    synchronized boolean isWaking() {
        return playing && !awake;
    }

    /** Whether nothing says that the sound goes elsewhere. */
    synchronized boolean isOnSpeaker() {
        AudioDeviceInfo device = track == null ? null : track.getRoutedDevice();
        return device == null || device.getType() == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER;
    }

    /** Returns false while the speaker is not running. */
    synchronized boolean sample(Status status) {
        if (!playing) {
            return false;
        }
        // The counter is an unsigned 32 bit value: 24 hours at 48 kHz.
        long head = track.getPlaybackHeadPosition() & 0xffffffffL;
        if (head == 0) {
            return false;
        }
        awake = true;
        long now = System.nanoTime();

        int underruns = heard ? underrunCount() - underrunsAtStart : 0;
        if (underruns > underrunsSeen) {
            underrunsSeen = underruns;
            if (targetFrames < MAX_BUFFER_FRAMES) {
                targetFrames = Math.min(targetFrames + GROW_FRAMES, MAX_BUFFER_FRAMES);
                applyBufferSize();
            }
        }

        status.epoch = epoch;
        status.targetFrames = targetFrames;
        status.playedFrames = playedBefore + head - primed;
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
