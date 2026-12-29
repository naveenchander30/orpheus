#include "clock.h"

#define WINDOW_NS	500000000ull
/* Critically damped, settles in roughly 20 seconds. */
#define KP		0.10
#define KI		(KP * KP / 4.0)

static double clamp(double v, double limit)
{
	return v > limit ? limit : v < -limit ? -limit : v;
}

void orpheus_clock_reset(struct orpheus_clock *c, bool keep_speed)
{
	/* The integral is the crystal difference between the two devices. It
	 * stays true across a pause, so keep it to skip relearning it. */
	double integral = keep_speed ? c->integral : 0.0;

	*c = (struct orpheus_clock) { .integral = integral, .speed = 1.0 + integral };
}

bool orpheus_clock_update(struct orpheus_clock *c, uint64_t now_ns,
		double fill_frames, double target_frames, double rate)
{
	double error, elapsed, integral, correction;

	if (c->window_count == 0)
		c->window_start = now_ns;
	c->window_sum += fill_frames;
	c->window_count++;

	if (now_ns - c->window_start < WINDOW_NS)
		return false;

	elapsed = (now_ns - c->window_start) / 1e9;
	c->fill = c->window_sum / c->window_count;
	c->valid = true;
	c->window_sum = 0.0;
	c->window_count = 0;

	/* Seconds of audio that are missing (positive) or too many. */
	error = (target_frames - c->fill) / rate;
	integral = c->integral + KI * error * elapsed;
	correction = KP * error + integral;

	/* Do not wind up while the output is already at its limit. */
	if (correction == clamp(correction, ORPHEUS_MAX_CORRECTION))
		c->integral = integral;

	c->speed = 1.0 + clamp(KP * error + c->integral, ORPHEUS_MAX_CORRECTION);
	return true;
}
