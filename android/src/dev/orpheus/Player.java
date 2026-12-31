package dev.orpheus;

import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.EOFException;
import java.io.File;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.List;

/**
 * Plays what the laptop sends.
 *
 * <p>The laptop starts this with app_process over adb and talks to it through stdin and stdout, so
 * the audio cannot take any route but the adb connection. The process ends when that closes.
 *
 * <p>With "keep-volume" it leaves the media volume alone. With "repair-volume" it only puts back the
 * volume that a player before it could not, because it was killed.
 */
public final class Player {
    private static final String TAG = "Orpheus";
    private static final int MAX_PAYLOAD = 1 << 20;
    private static final long STATUS_INTERVAL_MS = 25;
    private static final long WAKING_INTERVAL_MS = 4;
    private static final File VOLUME_NOTE = new File("/data/local/tmp/orpheus-volume");

    private Player() {}

    public static void main(String[] args) {
        int exitCode = 0;
        try {
            ShellApp.prepare();
            List<String> options = Arrays.asList(args);
            if (options.contains("repair-volume")) {
                volumeKeeper(null, true, (what, volume, max) -> {}).repair();
            } else {
                run(!options.contains("keep-volume"));
            }
        } catch (EOFException e) {
            Log.i(TAG, "laptop disconnected");
        } catch (Throwable e) {
            Log.e(TAG, "player failed", e);
            exitCode = 1;
        }
        // Audio and binder threads would otherwise keep the process around.
        System.exit(exitCode);
    }

    private static VolumeKeeper volumeKeeper(
            Output output, boolean enabled, VolumeKeeper.Listener listener)
            throws ReflectiveOperationException {
        MediaVolume speaker = new MediaVolume(ShellApp.context(), output);
        return new VolumeKeeper(speaker, VOLUME_NOTE, Process.myPid(), enabled, listener);
    }

    private static void run(boolean raiseVolume) throws IOException, ReflectiveOperationException {
        ByteBuffer header = buffer(Protocol.HEADER_SIZE);
        ByteBuffer payload = buffer(64 * 1024);

        readMessage(header, payload);
        if (header.getInt(0) != Protocol.HELLO
                || payload.remaining() < Protocol.HELLO_SIZE
                || payload.getInt(0) != Protocol.MAGIC
                || payload.getInt(4) != Protocol.VERSION
                || payload.getInt(8) != Protocol.RATE
                || payload.getInt(12) != Protocol.CHANNELS) {
            throw new IOException("unexpected greeting");
        }
        Output output = new Output(payload.getInt(16));
        VolumeKeeper volume = volumeKeeper(output, raiseVolume, Player::sendVolume);
        sendReady(payload.getInt(16));

        Thread reporter = new Thread(() -> report(output, volume), "orpheus-status");
        reporter.setDaemon(true);
        reporter.start();

        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO);
        try {
            while (true) {
                payload = readMessage(header, payload);
                switch (header.getInt(0)) {
                    case Protocol.START:
                        output.start(payload.getInt(0));
                        break;
                    case Protocol.DATA:
                        output.write(payload);
                        break;
                    case Protocol.STOP:
                        output.stop();
                        break;
                    default:
                        break; // from a newer laptop side
                }
            }
        } finally {
            output.release();
            volume.close();
        }
    }

    /** The only thread that writes once the player is ready. */
    private static void report(Output output, VolumeKeeper volume) {
        Output.Status status = new Output.Status();
        int epoch = 0;
        ByteBuffer message = buffer(Protocol.HEADER_SIZE + Protocol.STATUS_SIZE);
        try {
            volume.repair();
            while (true) {
                Thread.sleep(output.isWaking() ? WAKING_INTERVAL_MS : STATUS_INTERVAL_MS);
                boolean playing = output.sample(status);
                volume.check(playing, System.nanoTime());
                if (!playing) {
                    continue;
                }
                if (status.epoch != epoch) {
                    // The laptop sends nothing to hear before it knows that the speaker is awake.
                    epoch = status.epoch;
                    volume.raise(System.nanoTime());
                    output.sample(status); // that took a moment
                }
                message.clear();
                message.putInt(Protocol.STATUS).putInt(Protocol.STATUS_SIZE);
                message.putInt(status.epoch).putInt(status.targetFrames);
                message.putLong(status.playedFrames);
                message.putInt(status.outputFrames).putInt(status.underruns);
                message.flip();
                writeFully(message);
            }
        } catch (IOException | InterruptedException e) {
            Log.i(TAG, "status stopped: " + e.getMessage());
        }
    }

    private static void sendReady(int targetFrames) throws IOException {
        ByteBuffer message = buffer(Protocol.HEADER_SIZE + Protocol.HELLO_SIZE);
        message.putInt(Protocol.READY).putInt(Protocol.HELLO_SIZE);
        message.putInt(Protocol.MAGIC).putInt(Protocol.VERSION);
        message.putInt(Protocol.RATE).putInt(Protocol.CHANNELS).putInt(targetFrames);
        message.flip();
        writeFully(message);
    }

    private static void sendVolume(int what, int volume, int max) {
        ByteBuffer message = buffer(Protocol.HEADER_SIZE + Protocol.VOLUME_SIZE);
        message.putInt(Protocol.VOLUME).putInt(Protocol.VOLUME_SIZE);
        message.putInt(what).putInt(volume).putInt(max);
        message.flip();
        try {
            writeFully(message);
        } catch (IOException e) {
            Log.i(TAG, "volume not reported: " + e.getMessage());
        }
    }

    /** Fills header and payload, growing the payload buffer if needed. */
    private static ByteBuffer readMessage(ByteBuffer header, ByteBuffer payload)
            throws IOException {
        header.clear();
        readFully(header);
        int length = header.getInt(4);
        if (length < 0 || length > MAX_PAYLOAD) {
            throw new IOException("bad message length " + length);
        }
        ByteBuffer target = payload.capacity() >= length ? payload : buffer(length);
        target.clear();
        target.limit(length);
        readFully(target);
        target.flip();
        return target;
    }

    private static ByteBuffer buffer(int size) {
        return ByteBuffer.allocateDirect(size).order(ByteOrder.LITTLE_ENDIAN);
    }

    private static void readFully(ByteBuffer target) throws IOException {
        while (target.hasRemaining()) {
            try {
                if (Os.read(FileDescriptor.in, target) == 0) {
                    throw new EOFException();
                }
            } catch (ErrnoException e) {
                if (e.errno != OsConstants.EINTR) {
                    throw new IOException(e);
                }
            }
        }
    }

    private static void writeFully(ByteBuffer source) throws IOException {
        while (source.hasRemaining()) {
            try {
                Os.write(FileDescriptor.out, source);
            } catch (ErrnoException e) {
                if (e.errno != OsConstants.EINTR) {
                    throw new IOException(e);
                }
            }
        }
    }
}
