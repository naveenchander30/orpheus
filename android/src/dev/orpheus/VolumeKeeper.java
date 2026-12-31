package dev.orpheus;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;

/**
 * Turns the speaker all the way up while the laptop plays, so that only the laptop's slider sets
 * the loudness, and puts it back afterwards.
 *
 * <p>The volume belongs to the user. If they change it meanwhile it stays as they want it, and a
 * note on disk makes sure that it is put back even when this process gets killed.
 */
final class VolumeKeeper {
    /** The media volume of the tablet's own speaker. No other sounds and no other outputs. */
    interface Speaker {
        /** Whether media comes out of it now, and not out of headphones or Bluetooth. */
        boolean isInUse();

        /** Whether its volume can be read and set now, which can depend on isInUse. */
        boolean isReachable();

        int get();

        void set(int volume);

        int max();

        /** The media volume of whatever output is in use. */
        int inUse();
    }

    interface Listener {
        void onVolume(int what, int volume, int max);
    }

    /** Stopping for less than this does not move the volume. */
    static final long PAUSE_NANOS = 5_000_000_000L;

    private static final long CHECK_NANOS = 500_000_000L;

    private final Speaker speaker;
    private final File note;
    private final int pid;
    private final boolean enabled;
    private final Listener listener;

    private boolean raised;
    private int original;
    private int full;
    private boolean handsOff; // the user has set it while the laptop was playing
    private boolean closed;
    private long lastCheck;
    private long lastPlaying;

    VolumeKeeper(Speaker speaker, File note, int pid, boolean enabled, Listener listener) {
        this.speaker = speaker;
        this.note = note;
        this.pid = pid;
        this.enabled = enabled;
        this.listener = listener;
    }

    /** To be called when the speaker is running but nothing was heard yet. */
    synchronized void raise(long now) {
        lastPlaying = now;
        if (closed || handsOff) {
            return;
        }
        repair();
        if (!enabled || !speaker.isInUse()) {
            // Full volume in someone's ears can hurt.
            tell(enabled ? Protocol.VOLUME_OTHER_OUTPUT : Protocol.VOLUME_KEPT, speaker.inUse());
            return;
        }
        int volume = speaker.get();
        if (raised && volume == full) {
            return;
        }
        raised = false; // or changed since the music stopped, so that is what to go back to
        full = speaker.max();
        if (volume >= full) {
            return;
        }
        // First the note: being killed in between must not leave the volume up.
        if (!writeNote(volume)) {
            tell(Protocol.VOLUME_REFUSED, volume);
            return;
        }
        speaker.set(full);
        original = volume;
        raised = speaker.get() == full;
        if (!raised) {
            speaker.set(volume);
            note.delete();
        }
        tell(raised ? Protocol.VOLUME_RAISED : Protocol.VOLUME_REFUSED, volume);
    }

    /** To be called all the time, whether something is playing or not. */
    synchronized void check(boolean playing, long now) {
        if (playing) {
            lastPlaying = now;
        }
        if (!raised || now - lastCheck < CHECK_NANOS) {
            return;
        }
        lastCheck = now;
        if (!playing && now - lastPlaying > PAUSE_NANOS) {
            restore();
        } else if (playing && speaker.isReachable() && speaker.get() != full) {
            raised = false;
            handsOff = true;
            note.delete();
            tell(Protocol.VOLUME_CHANGED, speaker.get());
        }
    }

    /** Puts the volume back and never touches it again. */
    synchronized void close() {
        closed = true;
        if (raised) {
            restore();
        }
    }

    private void restore() {
        if (!speaker.isReachable()) {
            return; // the next check tries again, and after that the next player
        }
        if (speaker.get() == full) {
            speaker.set(original);
            tell(Protocol.VOLUME_RESTORED, original);
        }
        raised = false;
        note.delete();
    }

    /** Puts back what an earlier player left turned up when it was killed. */
    synchronized void repair() {
        int[] left = readNote();
        if (left == null || raised || !speaker.isReachable()) {
            return;
        }
        if (left[2] != pid && isPlayer(left[2])) {
            return; // not left behind, that one is still playing
        }
        if (speaker.get() == left[1]) {
            speaker.set(left[0]);
            tell(Protocol.VOLUME_RESTORED, left[0]);
        }
        note.delete();
    }

    private void tell(int what, int volume) {
        if (!closed) {
            listener.onVolume(what, volume, speaker.max());
        }
    }

    private boolean writeNote(int volume) {
        try (FileWriter writer = new FileWriter(note)) {
            writer.write(volume + " " + full + " " + pid + "\n");
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    /** What the volume was, what it was set to, and by which process. */
    private int[] readNote() {
        try {
            String[] fields = firstLine(note).split(" ");
            return new int[] {
                Integer.parseInt(fields[0]), Integer.parseInt(fields[1]), Integer.parseInt(fields[2])
            };
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    private static boolean isPlayer(int pid) {
        try {
            return firstLine(new File("/proc/" + pid + "/cmdline")).contains("dev.orpheus.Player");
        } catch (IOException e) {
            return false;
        }
    }

    private static String firstLine(File file) throws IOException {
        try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
            String line = reader.readLine();
            return line == null ? "" : line;
        }
    }
}
