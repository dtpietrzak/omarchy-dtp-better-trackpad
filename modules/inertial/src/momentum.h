#pragma once

#include <stdbool.h>

/* The momentum itself: no devices, no clocks, nothing from the system, so the
 * whole of it can be tested with made-up numbers.
 *
 * Two-finger scrolling arrives as small steps. Everything here is in screen pixels:
 * the daemon applies the compositor's own touchpad scroll factor first, so a speed
 * means the same thing on any touchpad. While the fingers move we only watch. When they lift, the speed they had becomes
 * the starting speed, and it dies away exponentially: the content keeps going
 * and settles, like a flick on a phone. */

#define ACCEL_MAX_POINTS 16
#define ACCEL_MAX_POLY 8

struct inertial_config {
	bool enabled;
	bool debug;
	/* yes: write live stats for the on-screen debugger (`omarchy-dtp-inertial debug on`). */
	bool overlay;
	/* The decay time constant: the milliseconds for the speed to fall to 1/e (about a
	 * third); the whole glide lasts three or four times that. It depends on how hard the
	 * flick was: a flick at min_velocity uses glide_min_ms, one at max_velocity
	 * glide_max_ms, and those in between in a straight line. */
	double glide_min_ms;
	double glide_max_ms;
	/* Slower than this when the fingers lift (pixels per second): no momentum. */
	double min_velocity;
	/* Faster than this is capped, so one wild flick can't run away. */
	double max_velocity;
	/* The speed is the average over this long before the fingers lift. */
	double window_ms;
	/* Fingers resting this long before lifting means they stopped: no momentum. */
	double pause_ms;
	/* The momentum ends below this speed (pixels per second). */
	double stop_velocity;
	/* A flick's distance multiplier, to taste. 1.0 matches the fingers' own speed. */
	double gain;
	/* How far one mouse-wheel notch scrolls on screen, in pixels. Apps differ
	 * (about 50-120); this converts the momentum's distance into notches. */
	double notch_px;
	/* The compositor's own scroll settings, for the touchpad that was read and the
	 * mouse the momentum is sent through. `omarchy-dtp-inertial sync` fills these in.
	 * (The touchpad factor scales the touchpad's raw units to pixels; the daemon applies it.) */
	double touchpad_scroll_factor;
	bool touchpad_natural;
	/* yes: send the coast the opposite way. A switch for a desktop whose scroll direction
	 * this program can't work out; the debugger shows which way it is sending. */
	bool reverse;
	double mouse_scroll_factor;
	bool mouse_natural;
	/* The virtual fingers. The coast is the two fingers carrying on after they lift, on a
	 * virtual touchpad with room_mm of extra surface on every side, so a long glide rarely
	 * runs off the edge. When one finger lifts first, wait this long for the other. */
	double room_mm;
	double lift_hold_ms;
	/* Before the virtual fingers lift mid-glide (stopped by a touch, or picked up at the edge
	 * of the room), they hold still this long, then make one tiny movement, so apps that
	 * coast on their own see the scroll ending at rest and don't fling. */
	double settle_ms;
	/* Scroll acceleration, applied to the fingers themselves on the virtual touchpad: the
	 * finger speed (px/s, as the touchpad scrolls without it) to the scrolling speed it
	 * makes. In between points it is a straight line, from 0 up to the first point, and past
	 * the last one it carries on along the last line. accel_max caps the scrolling speed
	 * (0: no cap). No points: no acceleration. */
	int accel_points;
	double accel_in[ACCEL_MAX_POINTS], accel_out[ACCEL_MAX_POINTS];
	/* Or a polynomial, which wins over the points when set: scroll = c0 + c1 x + c2 x^2 ...
	 * It is made to rise only: from 0 a straight line up to the polynomial's first low
	 * point (where a fit's tail would otherwise climb back up), and held level past its
	 * first high point. poly_lo and poly_hi are those two, worked out from the coefficients
	 * by accel_prepare. */
	int accel_poly_n;
	double accel_poly[ACCEL_MAX_POLY];
	double poly_lo, poly_hi;
	double accel_max;
	/* The finger speed is the average over this long. */
	double accel_window_ms;
};

void inertial_config_defaults(struct inertial_config *cfg);

/* Why the last lift did or did not coast. */
enum mo_reason { MO_COAST, MO_OFF, MO_NO_STEPS, MO_PAUSED, MO_SLOW };
const char *mo_reason_text(enum mo_reason r);

#define MO_SAMPLES 64

struct momentum {
	struct { double t, dx, dy; } samples[MO_SAMPLES];
	int head, count;
	double vx, vy; /* pixels per second, once the fingers have lifted */
	enum mo_reason reason; /* why the last lift did or did not coast */
	double last_speed; /* the release speed of the last lift, pixels per second, even when it did not coast */
	double tau;    /* the time constant in seconds, chosen at the lift from the flick's speed */
	bool active;
};

void mo_init(struct momentum *m);

/* The fingers moved: dx, dy pixels at time t (milliseconds). */
void mo_feed(struct momentum *m, double t, double dx, double dy);

/* The fingers lifted at time t. Returns true when momentum starts. */
bool mo_lift(struct momentum *m, double t, const struct inertial_config *cfg);

/* The fingers' speed right now, from the last few steps. Changes nothing. */
double mo_current_speed(const struct momentum *m, const struct inertial_config *cfg);

/* A touch, a click, the pointer moved: stop the coast now. Leaves the recent scroll steps
 * alone, because the fingers lifting can touch the pad again a moment before the lift
 * itself is reported, and that must not erase the speed they had. */
void mo_stop(struct momentum *m);

/* Forget everything, scroll steps included. */
void mo_cancel(struct momentum *m);

/* Advance dt seconds. Fills in how far the content should move in that time
 * (pixels). Returns false once the momentum has ended; the final step
 * may still carry a little distance. */
bool mo_step(struct momentum *m, double dt, const struct inertial_config *cfg, double *dx, double *dy);

/* Work out the polynomial's low and high points after its coefficients change. */
void accel_prepare(struct inertial_config *cfg);

/* Whether there is any acceleration at all. */
bool accel_on(const struct inertial_config *cfg);

/* The scrolling speed the acceleration curve makes of a finger speed, both px/s. */
double accel_speed(const struct inertial_config *cfg, double finger);

/* How much the fingers' movement is multiplied by at that finger speed. */
double accel_gain(const struct inertial_config *cfg, double finger);

/* A distance in pixels, as the touchpad would have scrolled it, to the
 * high-resolution mouse-wheel units that scroll the same distance, accumulating
 * what is too small to send yet in rem_x/rem_y. */
void mo_to_wheel(const struct inertial_config *cfg, double dx, double dy, double *rem_x, double *rem_y, int *hx,
		 int *hy);
