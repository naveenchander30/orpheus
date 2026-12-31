/* How much each tablet had to buffer, kept across connections and restarts.
 *
 * The tablet raises its buffer after every gap. Starting where it ended last time
 * spares the user from hearing the same gaps again. */
#ifndef ORPHEUS_MEMORY_H
#define ORPHEUS_MEMORY_H

#include <stdbool.h>
#include <stdint.h>

#define ORPHEUS_MIN_BUFFER_MS	10u
#define ORPHEUS_MAX_BUFFER_MS	250u

struct orpheus_memory {
	uint32_t buffer_ms;	/* to start with next time */
	double clean_s;		/* played without a gap since that changed */
};

/* There was a gap, and now the tablet buffers `buffer_ms`. */
void orpheus_memory_gap(struct orpheus_memory *m, uint32_t buffer_ms);
/* It played for `seconds` without a gap while buffering `buffer_ms`. Returns true
 * when that was long enough to try less next time, but not less than `least_ms`. */
bool orpheus_memory_played(struct orpheus_memory *m, uint32_t buffer_ms,
		uint32_t least_ms, double seconds);

/* One small file per tablet. Both return false when it cannot be used. */
bool orpheus_memory_load(struct orpheus_memory *m, const char *tablet);
bool orpheus_memory_save(const struct orpheus_memory *m, const char *tablet);

#endif
