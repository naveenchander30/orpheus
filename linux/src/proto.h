/* Wire format shared with android/src/dev/orpheus/Protocol.java.
 *
 * Every message is an 8 byte header followed by `length` bytes of payload.
 * All integers are little endian. Audio is interleaved 32 bit float. */
#ifndef ORPHEUS_PROTO_H
#define ORPHEUS_PROTO_H

#include <stdint.h>

#define ORPHEUS_MAGIC		0x4850524fu	/* "ORPH" */
#define ORPHEUS_VERSION		2

#define ORPHEUS_RATE		48000
#define ORPHEUS_CHANNELS	2
#define ORPHEUS_FRAME_SIZE	(ORPHEUS_CHANNELS * 4u)	/* bytes */

enum orpheus_msg {
	/* laptop to tablet */
	ORPHEUS_MSG_HELLO = 1,		/* struct orpheus_hello */
	ORPHEUS_MSG_START = 2,		/* uint32_t epoch */
	ORPHEUS_MSG_DATA = 3,		/* audio frames */
	ORPHEUS_MSG_STOP = 4,		/* no payload */
	/* tablet to laptop */
	ORPHEUS_MSG_READY = 16,		/* struct orpheus_hello */
	ORPHEUS_MSG_STATUS = 17,	/* struct orpheus_status */
	ORPHEUS_MSG_VOLUME = 18,	/* struct orpheus_volume */
};

/* What happened to the tablet's media volume. */
enum orpheus_volume_event {
	ORPHEUS_VOLUME_RAISED = 1,
	ORPHEUS_VOLUME_RESTORED = 2,
	ORPHEUS_VOLUME_CHANGED = 3,	/* by the user, so it stays */
	ORPHEUS_VOLUME_OTHER_OUTPUT = 4, /* not the speaker, so it stays */
	ORPHEUS_VOLUME_REFUSED = 5,	/* Android would not */
	ORPHEUS_VOLUME_KEPT = 6,	/* --keep-volume */
};

struct orpheus_header {
	uint32_t type;
	uint32_t length;
};

struct orpheus_hello {
	uint32_t magic;
	uint32_t version;
	uint32_t rate;
	uint32_t channels;
	uint32_t target_frames;		/* wanted distance between source and playback */
};

struct orpheus_status {
	uint32_t epoch;			/* from the last START */
	uint32_t target_frames;		/* raised by the tablet after an underrun */
	int64_t played_frames;		/* taken by the mixer since START, below 0
					 * while the player's own silence plays */
	uint32_t output_frames;		/* delay from the mixer to the speaker */
	uint32_t underruns;		/* since START */
};

struct orpheus_volume {
	uint32_t event;
	uint32_t volume;		/* before it was raised, otherwise as it is now */
	uint32_t max;
};

#endif
