package dev.orpheus;

import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.EOFException;
import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Plays what the laptop sends.
 *
 * <p>The laptop starts this with app_process over adb and talks to it through stdin and stdout, so
 * the audio cannot take any route but the adb connection. The process ends when that closes.
 */
public final class Player {
    private static final String TAG = "Orpheus";
    private static final int MAX_PAYLOAD = 1 << 20;
    private static final long STATUS_INTERVAL_MS = 25;
    private static final long WAKING_INTERVAL_MS = 4;

    private Player() {}

    public static void main(String[] args) {
        int exitCode = 0;
        try {
            ShellApp.prepare();
            run();
        } catch (EOFException e) {
            Log.i(TAG, "laptop disconnected");
        } catch (Throwable e) {
            Log.e(TAG, "player failed", e);
            exitCode = 1;
        }
        // Audio and binder threads would otherwise keep the process around.
        System.exit(exitCode);
    }

    private static void run() throws IOException {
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
        sendReady(payload.getInt(16));

        Thread reporter = new Thread(() -> report(output), "orpheus-status");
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
        }
    }

    private static void report(Output output) {
        Output.Status status = new Output.Status();
        ByteBuffer message = buffer(Protocol.HEADER_SIZE + Protocol.STATUS_SIZE);
        try {
            while (true) {
                Thread.sleep(output.isWaking() ? WAKING_INTERVAL_MS : STATUS_INTERVAL_MS);
                if (!output.sample(status)) {
                    continue;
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
