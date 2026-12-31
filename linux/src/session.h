/* One tablet: the player running on it and the sink that feeds it. */
#ifndef ORPHEUS_SESSION_H
#define ORPHEUS_SESSION_H

#include <pipewire/pipewire.h>

struct session;

struct session_config {
	struct pw_loop *loop;		/* main loop */
	struct pw_core *core;
	const char *player_path;	/* orpheus-player.jar on this machine */
	uint32_t latency_ms;		/* buffer on the tablet to start with */
	bool remember;			/* start with what it needed last time */
	bool keep_volume;		/* do not touch the tablet's media volume */
};

struct session *session_new(const struct session_config *config,
		const char *serial, const char *model);
void session_destroy(struct session *s);
/* A session outlives its cable, so that plugging back in is quick. */
void session_set_present(struct session *s, bool present);
const char *session_serial(const struct session *s);

#endif
