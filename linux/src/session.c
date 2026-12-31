#include "session.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <pipewire/thread.h>

#include <spa/param/audio/format-utils.h>
#include <spa/param/latency-utils.h>
#include <spa/utils/result.h>
#include <spa/utils/ringbuffer.h>

#include "adb.h"
#include "clock.h"
#include "log.h"
#include "memory.h"
#include "proto.h"

#define REMOTE_PLAYER	"/data/local/tmp/orpheus-player.jar"
/* The player speaks the protocol on stdout, so nothing else may write there. If it
 * gets killed, the shell that started it is still there to put the volume back.
 * Android sends both a SIGHUP when the connection closes, which would end them
 * before they can do that. They notice the closed connection anyway. */
#define PLAYER_COMMAND(option) \
	"exec:exec 2>/dev/null; trap '' HUP; export CLASSPATH=" REMOTE_PLAYER "; " \
	"app_process / dev.orpheus.Player" option " || " \
	"app_process / dev.orpheus.Player repair-volume </dev/null >/dev/null"

#define RING_SIZE	(1u << 19)	/* 1.3 s, must be a power of two */
#define RING_MASK	(RING_SIZE - 1)
#define SEND_SIZE	(32u * 1024)

/* A cable that wiggles should not throw the music onto the laptop speakers. */
#define GRACE_S		3
#define READY_TIMEOUT_MS	10000
#define SEND_TIMEOUT_S	2
#define RETRY_MAX_S	30
/* A sleeping speaker needs up to 0.3 s. Do not let the apps hang for ever. */
#define WAKE_TIMEOUT_NS	(1 * SPA_NSEC_PER_SEC)
#define WAKE_CHECK_NS	(2 * SPA_NSEC_PER_MSEC)
#define SAVE_EVERY_S	600
/* Beyond this much delay, catch up by dropping instead of speeding up. */
#define EXCESS_FRAMES	(ORPHEUS_RATE / 10)
/* The reading that shows a delay is often taken while it still grows. Right after
 * a skip one more goes unnoticed, so be strict then instead of late. */
#define SETTLE_WINDOWS	4
#define SETTLE_FRAMES	(ORPHEUS_RATE / 33)

struct session {
	struct session_config config;
	char serial[128];
	char id[128];			/* the same, safe in names of nodes and files */
	char model[64];

	/* main thread */
	struct pw_stream *stream;
	struct pw_loop *data_loop;
	struct spa_hook stream_listener;
	struct spa_source *grace;
	uint64_t latency_ns;
	struct spa_thread_utils *threads;
	struct spa_thread *thread;
	sem_t thread_known;		/* posted once `thread` is set */

	/* data thread, which PipeWire runs in real time */
	struct spa_source *timer;
	struct spa_io_position *position;
	uint64_t next_time;
	double applied_rate;

	/* network thread */
	struct orpheus_memory memory;
	double saved_clean_s;

	/* shared */
	atomic_bool quit;
	atomic_bool present;		/* plugged in and authorised */
	atomic_bool streaming;
	atomic_bool connected;
	atomic_uint epoch;		/* bumped each time playback starts */
	_Atomic uint64_t wait_until;	/* for the speaker, 0 when it is awake */
	_Atomic double speed;
	_Atomic uint64_t last_cycle;	/* when the ring was last filled */
	atomic_uint cycle_frames;
	_Atomic uint64_t longest_cycle;	/* between two fills, for the log */
	int wake;			/* eventfd, wakes the network thread */
	struct spa_ringbuffer ring;	/* data thread to network thread */
	uint8_t *ring_data;
};

static uint64_t now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return SPA_TIMESPEC_TO_NSEC(&ts);
}

static void wake_network(struct session *s)
{
	uint64_t one = 1;

	/* Can only fail when the counter is full, and then it is awake. */
	if (write(s->wake, &one, sizeof(one)) < 0)
		return;
}

/* ---- data thread ------------------------------------------------------- */

static void set_timer(struct session *s, uint64_t time)
{
	struct timespec value = {
		.tv_sec = time / SPA_NSEC_PER_SEC,
		.tv_nsec = time % SPA_NSEC_PER_SEC,
	}, interval = { 0 };

	pw_loop_update_timer(s->data_loop, s->timer,
			&value, &interval, true);
}

/* The sink is the clock of its graph. Each tick asks for one more quantum, at
 * the pace the tablet plays them. */
static void on_tick(void *data, uint64_t expirations)
{
	struct session *s = data;
	struct spa_io_position *pos = s->position;
	uint64_t now = now_ns(), duration = 1024, tick;
	uint32_t rate = ORPHEUS_RATE;
	double speed = atomic_load(&s->speed);
	bool late;

	if (!atomic_load(&s->streaming))
		return;
	/* Everything that plays into this sink stands still until the speaker is
	 * awake. That way nothing is lost and nothing piles up. */
	if (now < atomic_load(&s->wait_until) && atomic_load(&s->connected)) {
		s->next_time = now + WAKE_CHECK_NS;
		set_timer(s, s->next_time);
		return;
	}
	if (pos != NULL && pos->clock.target_rate.denom != 0) {
		duration = pos->clock.target_duration;
		rate = pos->clock.target_rate.denom;
	}

	/* After a suspend there is no point in replaying missed ticks. */
	late = now > s->next_time + 100 * SPA_NSEC_PER_MSEC;
	if (late)
		s->next_time = now;
	tick = s->next_time;
	s->next_time += (uint64_t) (duration * 1e9 / (rate * speed));
	set_timer(s, s->next_time);

	if (!pw_stream_is_driving(s->stream))
		return;
	if (pos != NULL) {
		pos->clock.nsec = tick;
		pos->clock.rate = pos->clock.target_rate;
		pos->clock.position += pos->clock.duration;
		pos->clock.duration = duration;
		pos->clock.delay = 0;
		pos->clock.rate_diff = speed;
		pos->clock.next_nsec = s->next_time;
#ifdef SPA_IO_CLOCK_FLAG_DISCONT	/* not in PipeWire 1.4 */
		SPA_FLAG_UPDATE(pos->clock.flags, SPA_IO_CLOCK_FLAG_DISCONT, late);
#endif
	}
	pw_stream_trigger_process(s->stream);
}

/* Hand one block to the network thread. */
static void store(struct session *s, const struct spa_data *d)
{
	uint32_t offset, size, index;
	int32_t filled;
	uint64_t now, since;

	if (d->data == NULL || !atomic_load(&s->connected))
		return;
	offset = SPA_MIN(d->chunk->offset, d->maxsize);
	size = SPA_MIN(d->chunk->size, d->maxsize - offset);
	size -= size % ORPHEUS_FRAME_SIZE;

	filled = spa_ringbuffer_get_write_index(&s->ring, &index);
	if (filled < 0 || filled + size > RING_SIZE)
		return;
	spa_ringbuffer_write_data(&s->ring, s->ring_data, RING_SIZE,
			index & RING_MASK, SPA_PTROFF(d->data, offset, void), size);
	spa_ringbuffer_write_update(&s->ring, index + size);

	atomic_store(&s->cycle_frames, size / ORPHEUS_FRAME_SIZE);
	now = now_ns();
	since = now - atomic_exchange(&s->last_cycle, now);
	if (since > atomic_load(&s->longest_cycle) && since < SPA_NSEC_PER_SEC)
		atomic_store(&s->longest_cycle, since);
}

static void on_process(void *data)
{
	struct session *s = data;
	struct pw_buffer *b;
	double rate;

	/* When another device drives the graph, the converter has to stretch
	 * the audio instead. */
	rate = pw_stream_is_driving(s->stream) ? 0.0 : atomic_load(&s->speed);
	if (rate != s->applied_rate) {
		pw_stream_set_rate(s->stream, rate);
		s->applied_rate = rate;
	}

	/* More than one block can be waiting after a delay. */
	while ((b = pw_stream_dequeue_buffer(s->stream)) != NULL) {
		store(s, &b->buffer->datas[0]);
		pw_stream_queue_buffer(s->stream, b);
	}
	wake_network(s);
}

static void on_io_changed(void *data, uint32_t id, void *area, uint32_t size)
{
	struct session *s = data;

	if (id == SPA_IO_Position)
		s->position = size >= sizeof(struct spa_io_position) ? area : NULL;
}

static int do_start(struct spa_loop *loop, bool async, uint32_t seq,
		const void *data, size_t size, void *user_data)
{
	struct session *s = user_data;

	s->next_time = now_ns();
	set_timer(s, s->next_time);
	return 0;
}

/* ---- main thread: the sink ---------------------------------------------- */

static void on_state_changed(void *data, enum pw_stream_state old,
		enum pw_stream_state state, const char *error)
{
	struct session *s = data;

	switch (state) {
	case PW_STREAM_STATE_STREAMING:
		atomic_store(&s->wait_until, now_ns() + WAKE_TIMEOUT_NS);
		atomic_fetch_add(&s->epoch, 1);
		atomic_store(&s->streaming, true);
		pw_loop_invoke(s->data_loop, do_start,
				0, NULL, 0, false, s);
		break;
	case PW_STREAM_STATE_ERROR:
		log_error("%s: sink failed: %s", s->model, error);
		SPA_FALLTHROUGH;
	default:
		atomic_store(&s->streaming, false);
		break;
	}
	wake_network(s);
}

static const struct pw_stream_events stream_events = {
	PW_VERSION_STREAM_EVENTS,
	.state_changed = on_state_changed,
	.io_changed = on_io_changed,
	.process = on_process,
};

static int do_remove_timer(struct spa_loop *loop, bool async, uint32_t seq,
		const void *data, size_t size, void *user_data)
{
	struct session *s = user_data;

	pw_loop_destroy_source(s->data_loop, s->timer);
	s->timer = NULL;
	return 0;
}

static void sink_destroy(struct session *s)
{
	if (s->stream == NULL)
		return;
	atomic_store(&s->streaming, false);
	pw_stream_disconnect(s->stream);
	/* The timer may be firing right now, so remove it on its own thread. */
	if (s->timer != NULL)
		pw_loop_invoke(s->data_loop, do_remove_timer, 0, NULL, 0, true, s);
	spa_hook_remove(&s->stream_listener);
	pw_stream_destroy(s->stream);
	s->stream = NULL;
	s->position = NULL;
	log_info("%s: output removed", s->model);
}

static int sink_create(struct session *s)
{
	uint8_t buffer[1024];
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
	const struct spa_pod *params[1];
	struct pw_properties *props;
	char name[160];
	uint32_t quantum = s->config.latency_ms >= 45 ? 512 :
			s->config.latency_ms >= 25 ? 256 : 128;
	int res;

	/* The name must not change between connections: it is how the desktop
	 * remembers the volume and that this was the chosen output. */
	snprintf(name, sizeof(name), "orpheus.%s", s->id);

	props = pw_properties_new(
			PW_KEY_MEDIA_CLASS, "Audio/Sink",
			PW_KEY_NODE_NAME, name,
			PW_KEY_NODE_VIRTUAL, "true",
			PW_KEY_DEVICE_ICON_NAME, "audio-speakers",
			PW_KEY_PRIORITY_SESSION, "900",	/* below built-in speakers */
			PW_KEY_PRIORITY_DRIVER, "3000",	/* above sound cards */
			"state.restore-props", "true",
			NULL);
	pw_properties_setf(props, PW_KEY_NODE_DESCRIPTION, "%s (USB)", s->model);
	/* Ask for about a quarter of the buffer at a time. */
	pw_properties_setf(props, PW_KEY_NODE_LATENCY, "%u/%u", quantum, ORPHEUS_RATE);
	atomic_store(&s->cycle_frames, quantum);

	s->stream = pw_stream_new(s->config.core, "Orpheus", props);
	if (s->stream == NULL)
		return -errno;
	pw_stream_add_listener(s->stream, &s->stream_listener, &stream_events, s);
	s->applied_rate = 0.0;
	s->latency_ns = 0;

	params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat,
			&SPA_AUDIO_INFO_RAW_INIT(
				.format = SPA_AUDIO_FORMAT_F32_LE,
				.rate = ORPHEUS_RATE,
				.channels = ORPHEUS_CHANNELS,
				.position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR }));
	res = pw_stream_connect(s->stream, PW_DIRECTION_INPUT, PW_ID_ANY,
			PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS |
			PW_STREAM_FLAG_DRIVER, params, 1);
	if (res < 0) {
		sink_destroy(s);
		return res;
	}
	/* The stream gets its data thread when it connects. */
	s->data_loop = pw_stream_get_data_loop(s->stream);
	s->timer = pw_loop_add_timer(s->data_loop, on_tick, s);
	log_info("%s: output added", s->model);
	return 0;
}

static void on_grace_over(void *data, uint64_t expirations)
{
	struct session *s = data;

	if (!atomic_load(&s->connected))
		sink_destroy(s);
}

static int do_connected(struct spa_loop *loop, bool async, uint32_t seq,
		const void *data, size_t size, void *user_data)
{
	struct session *s = user_data;
	struct timespec value = { 0 };
	int res;

	if (!atomic_load(&s->connected))
		value.tv_sec = GRACE_S;
	else if (s->stream == NULL && (res = sink_create(s)) < 0)
		log_error("%s: cannot create output: %s", s->model, spa_strerror(res));
	/* A zero time disarms the timer. */
	pw_loop_update_timer(s->config.loop, s->grace, &value, NULL, false);
	return 0;
}

/* Tell PipeWire how far behind the speaker is, so video stays in sync. */
static int do_latency(struct spa_loop *loop, bool async, uint32_t seq,
		const void *data, size_t size, void *user_data)
{
	struct session *s = user_data;
	uint64_t latency_ns = *(const uint64_t *) data;
	uint64_t change = latency_ns > s->latency_ns ?
			latency_ns - s->latency_ns : s->latency_ns - latency_ns;
	struct spa_process_latency_info process = { .ns = latency_ns };
	struct spa_latency_info info = SPA_LATENCY_INFO(SPA_DIRECTION_INPUT);
	uint8_t buffer[512];
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
	const struct spa_pod *params[2];

	/* Each update makes every player recompute, so skip small ones. */
	if (s->stream == NULL || change < 10 * SPA_NSEC_PER_MSEC)
		return 0;
	s->latency_ns = latency_ns;
	spa_process_latency_info_add(&process, &info);
	params[0] = spa_latency_build(&b, SPA_PARAM_Latency, &info);
	params[1] = spa_process_latency_build(&b, SPA_PARAM_ProcessLatency, &process);
	pw_stream_update_params(s->stream, params, 2);
	log_info("%s: delay to the speaker is %u ms", s->model,
			(unsigned) (latency_ns / SPA_NSEC_PER_MSEC));
	return 0;
}

static int do_save(struct spa_loop *loop, bool async, uint32_t seq,
		const void *data, size_t size, void *user_data)
{
	struct session *s = user_data;

	if (!orpheus_memory_save(data, s->id))
		log_debug("%s: cannot remember its buffer: %s", s->model, strerror(errno));
	return 0;
}

/* ---- network thread ----------------------------------------------------- */

struct link {
	int fd;
	bool started;
	bool awake;		/* the speaker is running, so audio may follow */
	uint32_t epoch;
	uint64_t sent;		/* frames since START */
	uint32_t skip;		/* frames to drop */
	uint32_t settling;	/* measurements left until a skip is over */
	uint32_t underruns;
	struct orpheus_volume volume;	/* last heard of, to say things once */
	uint64_t slowest_send;	/* from the ring to adb, for the log */
	struct orpheus_clock clock;
	uint8_t in[4096];
	size_t in_used;
	struct {
		struct orpheus_header header;
		uint8_t payload[SEND_SIZE];
	} out;
};

static int send_message(struct link *l, uint32_t type, uint32_t length)
{
	const uint8_t *p = (const uint8_t *) &l->out;
	size_t left = sizeof(l->out.header) + length;

	l->out.header = (struct orpheus_header) { type, length };
	while (left > 0) {
		ssize_t n = send(l->fd, p, left, MSG_NOSIGNAL);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		p += n;
		left -= n;
	}
	return 0;
}

static int send_audio(struct session *s, struct link *l)
{
	uint32_t epoch = atomic_load(&s->epoch), index, size;
	bool streaming = atomic_load(&s->streaming);
	uint64_t took;
	int32_t filled;

	if (streaming && (!l->started || epoch != l->epoch)) {
		memcpy(l->out.payload, &epoch, sizeof(epoch));
		if (send_message(l, ORPHEUS_MSG_START, sizeof(epoch)) < 0)
			return -1;
		atomic_store(&s->wait_until, now_ns() + WAKE_TIMEOUT_NS);
		l->started = true;
		l->awake = false;
		l->epoch = epoch;
		l->sent = 0;
		l->skip = 0;
		l->settling = 0;
		l->underruns = 0;
		orpheus_clock_reset(&l->clock, true);
		atomic_store(&s->speed, l->clock.speed);
	}

	while ((filled = spa_ringbuffer_get_read_index(&s->ring, &index)) > 0) {
		/* Audio only arrives before the speaker is awake when another
		 * device drives the graph. Playing it late would stay late. */
		bool drop = !l->started || !l->awake || l->skip > 0;

		size = SPA_MIN((uint32_t) filled, SEND_SIZE);
		if (l->skip > 0)
			size = SPA_MIN(size, l->skip * ORPHEUS_FRAME_SIZE);
		if (!drop)
			spa_ringbuffer_read_data(&s->ring, s->ring_data, RING_SIZE,
					index & RING_MASK, l->out.payload, size);
		spa_ringbuffer_read_update(&s->ring, index + size);
		if (drop) {
			l->skip -= SPA_MIN(l->skip, size / ORPHEUS_FRAME_SIZE);
			continue;
		}
		if (send_message(l, ORPHEUS_MSG_DATA, size) < 0)
			return -1;
		l->sent += size / ORPHEUS_FRAME_SIZE;
		took = now_ns() - atomic_load(&s->last_cycle);
		l->slowest_send = SPA_MAX(l->slowest_send, took);
	}

	if (!streaming && l->started) {
		if (send_message(l, ORPHEUS_MSG_STOP, 0) < 0)
			return -1;
		l->started = false;
	}
	return 0;
}

/* The first status after START means that the speaker is awake. It is playing the
 * silence that the player filled its buffer with. Add what is missing, so that
 * the music starts with the buffer at its target. */
static int start_audio(struct session *s, struct link *l, double missing)
{
	uint32_t left = (uint32_t) missing, frames;

	memset(l->out.payload, 0, sizeof(l->out.payload));
	for (; left > 0; left -= frames) {
		frames = SPA_MIN(left, SEND_SIZE / ORPHEUS_FRAME_SIZE);
		if (send_message(l, ORPHEUS_MSG_DATA, frames * ORPHEUS_FRAME_SIZE) < 0)
			return -1;
		l->sent += frames;
	}
	l->awake = true;
	atomic_store(&s->wait_until, 0);
	return 0;
}

/* Writing a file could stall the audio, so the main thread does it. */
static void save_memory(struct session *s)
{
	s->saved_clean_s = s->memory.clean_s;
	if (s->config.remember)
		pw_loop_invoke(s->config.loop, do_save, 0,
				&s->memory, sizeof(s->memory), false, s);
}

static int handle_status(struct session *s, struct link *l,
		const struct orpheus_status *status)
{
	uint64_t now = now_ns(), last = atomic_load(&s->last_cycle), latency;
	uint32_t index, buffer_ms = status->target_frames * 1000 / ORPHEUS_RATE;
	double fill, since, target, excess;

	if (!l->started || status->epoch != l->epoch)
		return 0;
	/* The tablet wants its buffer full, and one step is always on its way. */
	target = (double) status->target_frames + atomic_load(&s->cycle_frames);
	if (!l->awake) {
		/* Too much is possible as well, if the tablet has a larger
		 * buffer than it was asked for. Let that play out first. */
		excess = (double) l->sent - (double) status->played_frames - target;
		return excess > 0 ? 0 : start_audio(s, l, -excess);
	}
	/* Do not measure while dropping. The backlog that is still draining would
	 * count as new delay, and dropping that as well empties the buffer. */
	if (l->skip > 0)
		return 0;
	if (status->underruns != l->underruns) {
		log_info("%s: %u gaps so far, buffer now %u ms", s->model,
				status->underruns, buffer_ms);
		l->underruns = status->underruns;
		orpheus_memory_gap(&s->memory, buffer_ms);
		save_memory(s);
	}

	/* The laptop produces in steps and the tablet plays continuously, so
	 * measure against where the source would be between two steps. */
	since = now > last ? (now - last) / 1e9 * ORPHEUS_RATE : 0.0;
	since = SPA_MIN(since, 2.0 * atomic_load(&s->cycle_frames));
	fill = (double) l->sent + since - (double) status->played_frames +
		SPA_MAX(spa_ringbuffer_get_read_index(&s->ring, &index), 0) /
			(double) ORPHEUS_FRAME_SIZE;

	if (!orpheus_clock_update(&l->clock, now, fill, target, ORPHEUS_RATE))
		return 0;
	atomic_store(&s->speed, l->clock.speed);
	if (orpheus_memory_played(&s->memory, buffer_ms, s->config.latency_ms,
				ORPHEUS_WINDOW_NS / 1e9) ||
	    s->memory.clean_s > s->saved_clean_s + SAVE_EVERY_S)
		save_memory(s);
	log_debug("%s: fill %.1f ms, target %.1f ms, speed %+.0f ppm, output %.1f ms, "
			"longest cycle %.1f ms, slowest send %.1f ms",
			s->model, l->clock.fill * 1000 / ORPHEUS_RATE,
			target * 1000 / ORPHEUS_RATE,
			(l->clock.speed - 1.0) * 1e6,
			status->output_frames * 1000.0 / ORPHEUS_RATE,
			atomic_exchange(&s->longest_cycle, 0) / 1e6, l->slowest_send / 1e6);
	l->slowest_send = 0;

	excess = l->settling > 0 ? SETTLE_FRAMES : EXCESS_FRAMES;
	if (l->settling > 0)
		l->settling--;
	else if (l->clock.fill > target + excess)
		l->settling = SETTLE_WINDOWS;	/* one skip rarely gets it all */
	if (l->clock.fill > target + excess) {
		l->skip = (uint32_t) (l->clock.fill - target);
		orpheus_clock_reset(&l->clock, true);
		log_info("%s: %u ms behind, catching up", s->model,
				l->skip * 1000 / ORPHEUS_RATE);
		return 0;
	}
	latency = (uint64_t) ((SPA_MAX(l->clock.fill, 0.0) + status->output_frames) *
			SPA_NSEC_PER_SEC / ORPHEUS_RATE);
	pw_loop_invoke(s->config.loop, do_latency, 0, &latency, sizeof(latency), false, s);
	return 0;
}

static void handle_volume(struct session *s, struct link *l,
		const struct orpheus_volume *v)
{
	if (memcmp(v, &l->volume, sizeof(*v)) == 0)
		return;
	l->volume = *v;
	switch (v->event) {
	case ORPHEUS_VOLUME_RAISED:
		log_info("%s: turned its media volume up from %u to %u",
				s->model, v->volume, v->max);
		break;
	case ORPHEUS_VOLUME_RESTORED:
		log_info("%s: put its media volume back to %u of %u",
				s->model, v->volume, v->max);
		break;
	case ORPHEUS_VOLUME_CHANGED:
		log_info("%s: someone set its media volume to %u of %u, leaving it there",
				s->model, v->volume, v->max);
		break;
	case ORPHEUS_VOLUME_OTHER_OUTPUT:
		log_info("%s: does not play through its own speaker, "
				"leaving its media volume at %u of %u",
				s->model, v->volume, v->max);
		break;
	case ORPHEUS_VOLUME_REFUSED:
		log_info("%s: cannot turn up its media volume, it is at %u of %u",
				s->model, v->volume, v->max);
		break;
	case ORPHEUS_VOLUME_KEPT:
		if (v->volume < v->max / 2)
			log_info("%s: its media volume is only at %u of %u",
					s->model, v->volume, v->max);
		break;
	}
}

/* Read what the player sent. Returns -1 when the connection is gone. */
static int receive(struct session *s, struct link *l)
{
	struct orpheus_header header;
	struct orpheus_status status;
	struct orpheus_volume volume;
	size_t used = 0;
	ssize_t n = recv(l->fd, l->in + l->in_used, sizeof(l->in) - l->in_used, MSG_DONTWAIT);

	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return 0;
	if (n <= 0)
		return -1;
	l->in_used += n;

	while (l->in_used - used >= sizeof(header)) {
		memcpy(&header, l->in + used, sizeof(header));
		if (header.length > sizeof(l->in) - sizeof(header)) {
			log_error("%s: bad message from the player", s->model);
			return -1;
		}
		if (l->in_used - used < sizeof(header) + header.length)
			break;
		if (header.type == ORPHEUS_MSG_STATUS && header.length >= sizeof(status)) {
			memcpy(&status, l->in + used + sizeof(header), sizeof(status));
			if (handle_status(s, l, &status) < 0)
				return -1;
		} else if (header.type == ORPHEUS_MSG_VOLUME && header.length >= sizeof(volume)) {
			memcpy(&volume, l->in + used + sizeof(header), sizeof(volume));
			handle_volume(s, l, &volume);
		}
		used += sizeof(header) + header.length;
	}
	memmove(l->in, l->in + used, l->in_used - used);
	l->in_used -= used;
	return 0;
}

/* Greet the player and wait until it is up. */
static int handshake(struct session *s, struct link *l)
{
	struct orpheus_hello hello = {
		.magic = ORPHEUS_MAGIC,
		.version = ORPHEUS_VERSION,
		.rate = ORPHEUS_RATE,
		.channels = ORPHEUS_CHANNELS,
		.target_frames = (s->config.remember ? s->memory.buffer_ms :
				s->config.latency_ms) * ORPHEUS_RATE / 1000,
	};
	struct {
		struct orpheus_header header;
		struct orpheus_hello hello;
	} ready;
	uint64_t deadline = now_ns() + READY_TIMEOUT_MS * SPA_NSEC_PER_MSEC;

	memcpy(l->out.payload, &hello, sizeof(hello));
	if (send_message(l, ORPHEUS_MSG_HELLO, sizeof(hello)) < 0)
		return -1;

	while (l->in_used < sizeof(ready)) {
		struct pollfd p = { .fd = l->fd, .events = POLLIN };
		uint64_t now = now_ns();
		ssize_t n;

		if (atomic_load(&s->quit) || now >= deadline) {
			errno = ETIMEDOUT;
			return -1;
		}
		if (poll(&p, 1, 200) <= 0)
			continue;
		n = recv(l->fd, l->in + l->in_used, sizeof(ready) - l->in_used, 0);
		if (n <= 0) {
			errno = n == 0 ? ECONNRESET : errno;
			return -1;
		}
		l->in_used += n;
	}
	memcpy(&ready, l->in, sizeof(ready));
	l->in_used = 0;
	if (ready.header.type != ORPHEUS_MSG_READY || ready.hello.magic != ORPHEUS_MAGIC ||
	    ready.hello.version != ORPHEUS_VERSION) {
		errno = EPROTO;
		return -1;
	}
	return 0;
}

static int start_player(struct session *s)
{
	struct timeval timeout = { .tv_sec = SEND_TIMEOUT_S };
	int fd;

	if (adb_push(s->serial, s->config.player_path, REMOTE_PLAYER) < 0)
		return -1;
	if ((fd = adb_open(s->serial, s->config.keep_volume ?
			PLAYER_COMMAND(" keep-volume") : PLAYER_COMMAND(""))) >= 0)
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
	return fd;
}

static void pump(struct session *s, struct link *l)
{
	struct pollfd fds[2] = {
		{ .fd = s->wake, .events = POLLIN },
		{ .fd = l->fd, .events = POLLIN },
	};
	uint64_t count;

	while (!atomic_load(&s->quit) && atomic_load(&s->present)) {
		if (poll(fds, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		if (fds[0].revents && read(s->wake, &count, sizeof(count)) < 0 && errno != EAGAIN)
			return;
		if (send_audio(s, l) < 0)
			return;
		if (fds[1].revents && receive(s, l) < 0)
			return;
	}
}

/* Sleep for a while, but notice being unplugged and plugged in again. */
static void wait_before_retry(struct session *s, int seconds)
{
	uint64_t deadline = now_ns() + seconds * SPA_NSEC_PER_SEC, now = 0, count;
	bool was_present = atomic_load(&s->present), present = was_present;

	while (!atomic_load(&s->quit)) {
		struct pollfd p = { .fd = s->wake, .events = POLLIN };

		present = atomic_load(&s->present);
		now = now_ns();
		if (present && (!was_present || now >= deadline))
			return;
		was_present = present;
		if (poll(&p, 1, present ? (int) ((deadline - now) / SPA_NSEC_PER_MSEC) + 1 : -1) > 0 &&
		    read(s->wake, &count, sizeof(count)) < 0 && errno != EAGAIN)
			return;
	}
}

static void *network_thread(void *data)
{
	struct session *s = data;
	struct link *l = calloc(1, sizeof(*l));
	int retry = 1, res;

	/* On a busy machine this thread can get far before the one that
	 * started it learns its handle, which is needed below. */
	while (sem_wait(&s->thread_known) < 0 && errno == EINTR)
		;
	while (l != NULL && !atomic_load(&s->quit)) {
		l->started = false;
		l->in_used = 0;
		l->volume = (struct orpheus_volume) { 0 };
		if ((l->fd = start_player(s)) >= 0 && handshake(s, l) == 0) {
			retry = 1;
			atomic_store(&s->connected, true);
			pw_loop_invoke(s->config.loop, do_connected, 0, NULL, 0, false, s);
			/* Keeps the music going while the machine is busy. */
			if ((res = spa_thread_utils_acquire_rt(s->threads, s->thread, -1)) < 0)
				log_debug("%s: no real time priority: %s", s->model,
						spa_strerror(res));
			pump(s, l);
			spa_thread_utils_drop_rt(s->threads, s->thread);
			atomic_store(&s->connected, false);
			pw_loop_invoke(s->config.loop, do_connected, 0, NULL, 0, false, s);
			if (!atomic_load(&s->quit))
				log_info("%s: disconnected", s->model);
		} else if (!atomic_load(&s->quit) && atomic_load(&s->present)) {
			log_error("%s: player did not start (%s), trying again in %d s",
					s->model, strerror(errno), retry);
		}
		if (l->fd >= 0)
			close(l->fd);
		wait_before_retry(s, retry);
		retry = SPA_MIN(retry * 2, RETRY_MAX_S);
	}
	free(l);
	return NULL;
}

/* ---- lifetime ------------------------------------------------------------ */

struct session *session_new(const struct session_config *config,
		const char *serial, const char *model)
{
	struct session *s = calloc(1, sizeof(*s));

	if (s == NULL)
		return NULL;
	s->config = *config;
	snprintf(s->serial, sizeof(s->serial), "%s", serial);
	snprintf(s->model, sizeof(s->model), "%s", model[0] ? model : "Android tablet");
	snprintf(s->id, sizeof(s->id), "%s", serial);
	for (char *c = s->id; *c; c++)
		if (strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-", *c) == NULL)
			*c = '_';
	s->memory.buffer_ms = config->latency_ms;
	if (config->remember && orpheus_memory_load(&s->memory, s->id) &&
	    s->memory.buffer_ms != config->latency_ms)
		log_info("%s: needed a buffer of %u ms last time", s->model, s->memory.buffer_ms);
	s->saved_clean_s = s->memory.clean_s;
	atomic_store(&s->speed, 1.0);
	atomic_store(&s->present, true);
	spa_ringbuffer_init(&s->ring);
	s->ring_data = calloc(1, RING_SIZE);
	sem_init(&s->thread_known, 0, 0);
	s->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	s->grace = pw_loop_add_timer(config->loop, on_grace_over, s);
	/* Only threads that PipeWire made can ask it for real time priority. */
	s->threads = pw_context_get_object(pw_core_get_context(config->core),
			SPA_TYPE_INTERFACE_ThreadUtils);
	if (s->threads == NULL)
		s->threads = pw_thread_utils_get();
	if (s->ring_data != NULL && s->wake >= 0 && s->grace != NULL)
		s->thread = spa_thread_utils_create(s->threads, NULL, network_thread, s);
	if (s->thread == NULL) {
		if (s->grace != NULL)
			pw_loop_destroy_source(config->loop, s->grace);
		if (s->wake >= 0)
			close(s->wake);
		sem_destroy(&s->thread_known);
		free(s->ring_data);
		free(s);
		return NULL;
	}
	sem_post(&s->thread_known);
	return s;
}

static int do_nothing(struct spa_loop *loop, bool async, uint32_t seq,
		const void *data, size_t size, void *user_data)
{
	return 0;
}

void session_destroy(struct session *s)
{
	atomic_store(&s->quit, true);
	wake_network(s);
	spa_thread_utils_join(s->threads, s->thread, NULL);
	/* Run what the thread queued on this loop before it ended. */
	pw_loop_invoke(s->config.loop, do_nothing, 0, NULL, 0, true, s);
	sink_destroy(s);
	pw_loop_destroy_source(s->config.loop, s->grace);
	close(s->wake);
	sem_destroy(&s->thread_known);
	free(s->ring_data);
	free(s);
}

void session_set_present(struct session *s, bool present)
{
	if (atomic_exchange(&s->present, present) != present)
		wake_network(s);
}

const char *session_serial(const struct session *s)
{
	return s->serial;
}
