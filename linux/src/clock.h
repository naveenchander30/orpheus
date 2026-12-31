/* Keeps the laptop's audio graph running at the speed of the tablet's DAC.
 *
 * The tablet reports how many frames it has played. The distance between what
 * the laptop produced and what the tablet played is the fill. A slow PI loop
 * nudges the speed of the graph so that the fill stays on target, which means
 * no samples have to be dropped, repeated or resampled. */
#ifndef ORPHEUS_CLOCK_H
#define ORPHEUS_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#define ORPHEUS_WINDOW_NS	500000000ull	/* one averaged measurement */
#define ORPHEUS_MAX_CORRECTION	0.005	/* 0.5 %, less than a tenth of a semitone */

struct orpheus_clock {
	double window_sum;
	uint32_t window_count;
	uint64_t window_start;
	double integral;
	double speed;		/* 1.0 is nominal, above is faster */
	double fill;		/* last averaged fill in frames */
	bool valid;		/* fill holds a measurement */
};

void orpheus_clock_reset(struct orpheus_clock *c, bool keep_speed);

/* Add one measurement. Returns true when a window closed and speed and fill
 * were updated. */
bool orpheus_clock_update(struct orpheus_clock *c, uint64_t now_ns,
		double fill_frames, double target_frames, double rate);

#endif
