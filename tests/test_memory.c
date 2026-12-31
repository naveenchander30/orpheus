/* Checks how the buffer of a tablet is remembered, without waiting for hours. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../linux/src/memory.h"

#define LEAST	50

static int failures;

static void check(int ok, const char *what, double value)
{
	printf("%s memory: %s (%.0f)\n", ok ? "ok  " : "FAIL", what, value);
	failures += !ok;
}

/* Plays for hours with the buffer that was remembered at the start. */
static void evening(struct orpheus_memory *m, double hours)
{
	uint32_t in_use = m->buffer_ms;

	for (double t = 0.0; t < hours * 3600.0; t += 0.5)
		orpheus_memory_played(m, in_use, LEAST, 0.5);
}

int main(void)
{
	char dir[] = "/tmp/orpheus-memory-XXXXXX", path[256];
	struct orpheus_memory m = { .buffer_ms = LEAST }, other = { 0 };
	int evenings = 0, ok;
	FILE *f;

	orpheus_memory_gap(&m, 100);
	evening(&m, 1.9);
	check(m.buffer_ms == 100, "keeps what was needed", m.buffer_ms);
	evening(&m, 0.2);
	check(m.buffer_ms == 90, "tries less after two hours, over several evenings", m.buffer_ms);
	orpheus_memory_gap(&m, 100);
	evening(&m, 9.0);
	check(m.buffer_ms == 90, "one step at a time", m.buffer_ms);
	for (; m.buffer_ms > LEAST && evenings < 100; evenings++)
		evening(&m, 2.1);
	check(evenings == 4, "evenings until it is back at the default", evenings);
	evening(&m, 9.0);
	check(m.buffer_ms == LEAST, "never goes below the default", m.buffer_ms);

	if (mkdtemp(dir) == NULL)
		return 1;
	setenv("XDG_STATE_HOME", dir, 1);
	check(!orpheus_memory_load(&other, "tablet"), "nothing to load at first", 0);
	m = (struct orpheus_memory) { .buffer_ms = 120, .clean_s = 600.0 };
	ok = orpheus_memory_save(&m, "tablet") && orpheus_memory_load(&other, "tablet");
	check(ok && other.buffer_ms == 120 && other.clean_s == 600.0,
			"comes back from the file", other.buffer_ms);
	snprintf(path, sizeof(path), "%s/orpheus/tablet", dir);
	if ((f = fopen(path, "w")) != NULL) {
		fputs("buffer 99999 ms, 0 s without a gap\n", f);
		fclose(f);
	}
	check(!orpheus_memory_load(&other, "tablet") && other.buffer_ms == 120,
			"ignores a file that makes no sense", other.buffer_ms);

	unlink(path);
	snprintf(path, sizeof(path), "%s/orpheus", dir);
	rmdir(path);
	rmdir(dir);
	return failures != 0;
}
