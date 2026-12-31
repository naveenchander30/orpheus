#include "memory.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* One bad evening should not cost delay for ever, so go back down in small steps.
 * Each step risks a gap, so not often: about once per film. */
#define CLEAN_S		(2 * 3600.0)
#define STEP_MS		10u

void orpheus_memory_gap(struct orpheus_memory *m, uint32_t buffer_ms)
{
	*m = (struct orpheus_memory) { .buffer_ms = buffer_ms };
}

bool orpheus_memory_played(struct orpheus_memory *m, uint32_t buffer_ms,
		uint32_t least_ms, double seconds)
{
	/* Already lowered. Only the size in use has proven itself, so wait
	 * until the lower one is in use before going further. */
	if (m->buffer_ms < buffer_ms)
		return false;
	m->clean_s += seconds;
	if (m->clean_s < CLEAN_S || m->buffer_ms < least_ms + STEP_MS)
		return false;
	*m = (struct orpheus_memory) { .buffer_ms = m->buffer_ms - STEP_MS };
	return true;
}

static FILE *open_file(const char *tablet, const char *mode)
{
	const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
	char path[PATH_MAX];

	if (state != NULL && state[0] == '/')
		snprintf(path, sizeof(path), "%s", state);
	else if (home != NULL)
		snprintf(path, sizeof(path), "%s/.local/state", home);
	else
		return NULL;
	if (mode[0] == 'w')
		mkdir(path, 0700);
	snprintf(path + strlen(path), sizeof(path) - strlen(path), "/orpheus");
	if (mode[0] == 'w')
		mkdir(path, 0700);
	snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s", tablet);
	return fopen(path, mode);
}

bool orpheus_memory_load(struct orpheus_memory *m, const char *tablet)
{
	struct orpheus_memory found;
	FILE *f = open_file(tablet, "re");
	bool ok;

	if (f == NULL)
		return false;
	ok = fscanf(f, "buffer %u ms, %lf s without a gap",
			&found.buffer_ms, &found.clean_s) == 2 &&
		found.buffer_ms >= ORPHEUS_MIN_BUFFER_MS &&
		found.buffer_ms <= ORPHEUS_MAX_BUFFER_MS && found.clean_s >= 0.0;
	fclose(f);
	if (ok)
		*m = found;
	return ok;
}

bool orpheus_memory_save(const struct orpheus_memory *m, const char *tablet)
{
	FILE *f = open_file(tablet, "we");

	if (f == NULL)
		return false;
	fprintf(f, "buffer %u ms, %.0f s without a gap\n", m->buffer_ms, m->clean_s);
	return fclose(f) == 0;
}
