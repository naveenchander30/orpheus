package dev.orpheus;

/** Wire format shared with linux/src/proto.h. All integers are little endian. */
final class Protocol {
    static final int MAGIC = 0x4850524f; // "ORPH"
    static final int VERSION = 2;

    static final int RATE = 48000;
    static final int CHANNELS = 2;
    static final int FRAME_SIZE = CHANNELS * 4; // 32 bit float

    static final int HEADER_SIZE = 8;
    static final int HELLO_SIZE = 20;
    static final int STATUS_SIZE = 24;
    static final int VOLUME_SIZE = 12;

    static final int HELLO = 1;
    static final int START = 2;
    static final int DATA = 3;
    static final int STOP = 4;
    static final int READY = 16;
    static final int STATUS = 17;
    static final int VOLUME = 18;

    // What happened to the media volume.
    static final int VOLUME_RAISED = 1;
    static final int VOLUME_RESTORED = 2;
    static final int VOLUME_CHANGED = 3; // by the user, so it stays
    static final int VOLUME_OTHER_OUTPUT = 4; // not the speaker, so it stays
    static final int VOLUME_REFUSED = 5; // Android would not
    static final int VOLUME_KEPT = 6; // not wanted

    private Protocol() {}
}
