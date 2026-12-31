package dev.orpheus;

import java.io.File;
import java.io.FileWriter;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** Runs the rules for the tablet's volume against a tablet that is only a few numbers. */
final class VolumeTest {
    private static final long SECOND = 1_000_000_000L;
    private static final int PID = 1; // nobody else's: the note of a dead player has 0

    private static final class Tablet implements VolumeKeeper.Speaker {
        int speaker = 3;
        int headphones = 5;
        boolean onSpeaker = true;
        boolean old; // before Android 14 only the output in use can be reached
        boolean refuses;

        @Override
        public boolean isInUse() {
            return onSpeaker;
        }

        @Override
        public boolean isReachable() {
            return !old || onSpeaker;
        }

        @Override
        public int get() {
            return old && !onSpeaker ? headphones : speaker;
        }

        @Override
        public void set(int volume) {
            if (refuses) {
                return;
            }
            if (old && !onSpeaker) {
                headphones = volume;
            } else {
                speaker = volume;
            }
        }

        @Override
        public int max() {
            return 16;
        }

        @Override
        public int inUse() {
            return onSpeaker ? speaker : headphones;
        }
    }

    private static int failures;

    private final Tablet tablet = new Tablet();
    private final List<Integer> events = new ArrayList<>();
    private final File note;
    private VolumeKeeper keeper;
    private long now = 100 * SECOND;

    private VolumeTest(File note) {
        this.note = note;
        connect(true);
    }

    private void connect(boolean enabled) {
        keeper = new VolumeKeeper(tablet, note, PID, enabled, (what, volume, max) -> events.add(what));
        keeper.repair();
    }

    /** The music plays or pauses for a while. */
    private void pass(boolean playing, double seconds) {
        for (long end = now + (long) (seconds * SECOND); now < end; now += SECOND / 40) {
            keeper.check(playing, now);
        }
    }

    private void play(double seconds) {
        keeper.raise(now);
        pass(true, seconds);
    }

    private void leaveNote(int original, int raised, int pid) throws IOException {
        try (FileWriter writer = new FileWriter(note)) {
            writer.write(original + " " + raised + " " + pid + "\n");
        }
    }

    private void expect(String what, int speaker, boolean noted, Integer... expected) {
        boolean ok =
                tablet.speaker == speaker
                        && tablet.headphones == 5
                        && note.exists() == noted
                        && events.equals(List.of(expected));
        System.out.printf(
                "%s volume: %s%s%n",
                ok ? "ok  " : "FAIL",
                what,
                ok ? "" : ", speaker " + tablet.speaker + ", headphones " + tablet.headphones
                        + ", note " + note.exists() + ", events " + events);
        failures += ok ? 0 : 1;
        events.clear();
    }

    public static void main(String[] args) throws IOException {
        File note = File.createTempFile("orpheus-volume", null);
        for (boolean old : new boolean[] {false, true}) {
            note.delete();
            run(note, old);
        }
        note.delete();
        System.exit(failures == 0 ? 0 : 1);
    }

    private static void run(File note, boolean old) throws IOException {
        String on = old ? " (old Android)" : "";

        VolumeTest t = new VolumeTest(note);
        t.tablet.old = old;
        t.play(60);
        t.expect("up while playing" + on, 16, true, Protocol.VOLUME_RAISED);
        t.pass(false, 4);
        t.play(10);
        t.expect("no change in a short pause" + on, 16, true);
        t.pass(false, 6);
        t.expect("back after stopping" + on, 3, false, Protocol.VOLUME_RESTORED);
        t.play(1);
        t.keeper.close();
        t.expect("back at once when unplugged" + on, 3, false, Protocol.VOLUME_RAISED);
        t.keeper.raise(t.now);
        t.expect("not up again after that" + on, 3, false);

        t = new VolumeTest(note);
        t.tablet.old = old;
        t.play(5);
        t.tablet.speaker = 9;
        t.pass(true, 5);
        t.pass(false, 10);
        t.play(5);
        t.keeper.close();
        t.expect("the user's choice while playing stays" + on, 9, false,
                Protocol.VOLUME_RAISED, Protocol.VOLUME_CHANGED);

        t = new VolumeTest(note);
        t.tablet.old = old;
        t.play(5);
        t.pass(false, 2);
        t.tablet.speaker = 7;
        t.pass(false, 10);
        t.expect("the user's choice after stopping stays" + on, 7, false, Protocol.VOLUME_RAISED);

        t = new VolumeTest(note);
        t.tablet.old = old;
        t.tablet.onSpeaker = false;
        t.play(5);
        t.keeper.close();
        t.expect("headphones are left alone" + on, 3, false, Protocol.VOLUME_OTHER_OUTPUT);

        t = new VolumeTest(note);
        t.tablet.old = old;
        t.play(5);
        t.tablet.onSpeaker = false;
        t.pass(true, 5);
        t.keeper.close();
        t.expect("headphones plugged in while playing are left alone" + on, old ? 16 : 3, old,
                Protocol.VOLUME_RAISED);
        t.tablet.onSpeaker = true;
        t.connect(true);
        t.expect("and the speaker is back by the next start" + on, 3, false,
                old ? new Integer[] {Protocol.VOLUME_RESTORED} : new Integer[0]);

        t = new VolumeTest(note);
        t.tablet.old = old;
        t.leaveNote(4, 16, 0);
        t.tablet.speaker = 16;
        t.connect(true);
        t.expect("repaired after a killed player" + on, 4, false, Protocol.VOLUME_RESTORED);
        t.leaveNote(4, 16, 0);
        t.tablet.speaker = 11;
        t.connect(true);
        t.expect("but not what the user chose since" + on, 11, false);

        t = new VolumeTest(note);
        t.tablet.old = old;
        t.tablet.speaker = 16;
        t.play(5);
        t.keeper.close();
        t.expect("nothing to do at full volume" + on, 16, false);

        t = new VolumeTest(note);
        t.tablet.old = old;
        t.tablet.refuses = true;
        t.play(5);
        t.keeper.close();
        t.expect("says so when Android refuses" + on, 3, false, Protocol.VOLUME_REFUSED);

        t.tablet.refuses = false;
        t.connect(false);
        t.play(5);
        t.keeper.close();
        t.expect("switched off" + on, 3, false, Protocol.VOLUME_KEPT);
    }
}
