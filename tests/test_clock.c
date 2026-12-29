/* Runs the clock control against a simulated tablet, much faster than real time. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../linux/src/clock.h"

#define RATE	48000.0
#define TARGET	2400.0		/* 50 ms */
#define STEP	0.025		/* one status message */

static int failures;

static void check(int ok, const char *name, const char *what, double value)
{
	printf("%s %-28s %s = %.3f\n", ok ? "ok  " : "FAIL", name, what, value);
	failures += !ok;
}

static double noise(double frames)
{
	return ((double) rand() / RAND_MAX * 2.0 - 1.0) * frames;
}

/* Tablet runs `ppm` faster than the laptop and starts at `fill` frames. */
static void simulate(const char *name, double ppm, double fill, double jitter)
{
	struct orpheus_clock c = { 0 };
	double worst_late = 0.0, max_step = 0.0, lowest = fill, last = 1.0;

	orpheus_clock_reset(&c, false);
	for (double t = 0.0; t < 600.0; t += STEP) {
		fill += RATE * STEP * (c.speed - (1.0 + ppm * 1e-6));
		if (fill < lowest)
			lowest = fill;
		if (orpheus_clock_update(&c, (uint64_t) (t * 1e9),
					fill + noise(jitter), TARGET, RATE)) {
			max_step = fmax(max_step, fabs(c.speed - last));
			last = c.speed;
		}
		if (t > 120.0)
			worst_late = fmax(worst_late, fabs(fill - TARGET));
	}
	check(worst_late < 0.005 * RATE, name, "error after 2 min (ms)", worst_late * 1000 / RATE);
	check(fabs(c.integral * 1e6 - ppm) < 30.0, name, "learned drift (ppm)", c.integral * 1e6);
	check(fabs(c.speed - 1.0) <= ORPHEUS_MAX_CORRECTION + 1e-9, name, "speed", c.speed);
	check(lowest > 0.6 * fmin(TARGET, fill), name, "lowest fill (ms)", lowest * 1000 / RATE);
}

int main(void)
{
	struct orpheus_clock c = { 0 };

	srand(1);
	simulate("same speed", 0, TARGET, 0);
	simulate("tablet 100 ppm fast", 100, TARGET, 480);
	simulate("tablet 300 ppm slow", -300, TARGET, 480);
	simulate("starts 60 ms too full", 50, TARGET + 2880, 480);

	c.integral = 1e-4;
	c.speed = 1.004;
	orpheus_clock_reset(&c, true);
	check(fabs(c.speed - 1.0001) < 1e-9, "pause", "speed kept", c.speed);
	return failures != 0;
}
