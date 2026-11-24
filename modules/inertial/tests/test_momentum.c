#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../src/config.h"
#include "../src/momentum.h"

static int failures;

#define CHECK(cond, msg)                                              \
	do {                                                          \
		if (!(cond)) {                                        \
			fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
			failures++;                                   \
		}                                                     \
	} while (0)

/* Fingers moving at `speed` px/s (vertically) for `ms`, one step every 8 ms; returns the time after. */
static double scroll(struct momentum *m, double t, double speed, double ms, double dir)
{
	for (double end = t + ms; t < end; t += 8)
		mo_feed(m, t, 0, dir * speed * 0.008);
	return t;
}

static double coast(struct momentum *m, const struct inertial_config *cfg, double *ms_out, double *dx_total)
{
	double dx, dy, total = 0, ms = 0;

	*dx_total = 0;
	while (mo_step(m, 0.008, cfg, &dx, &dy) && ms < 20000) {
		total += dy;
		*dx_total += dx;
		ms += 8;
	}
	total += dy;
	*ms_out = ms;
	return total;
}

static void test_flick_coasts_and_stops(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t, ms, dx, total, v0, v1;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	t = scroll(&m, 0, 1200, 100, +1);
	CHECK(mo_lift(&m, t, &cfg), "a fast flick coasts");
	v0 = m.vy;
	CHECK(v0 > 1000 && v0 < 1400, "starting speed is about the fingers' speed");
	total = coast(&m, &cfg, &ms, &dx);
	/* Exponential decay: distance is about speed * glide, until it falls under stop_velocity. */
	CHECK(total > 1200 * 0.4 * 0.9 && total < 1200 * 0.4 * 1.05, "distance is about speed times glide");
	CHECK(ms > 400 && ms < 3000, "it settles in a second or two");
	CHECK(!m.active, "and has stopped");
	v1 = m.vy;
	CHECK(v1 == 0, "no speed left");
	CHECK(dx == 0, "a vertical flick doesn't drift sideways");
}

static void test_direction_is_kept(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t, ms, dx, up, down;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	t = scroll(&m, 0, 1000, 80, -1);
	CHECK(mo_lift(&m, t, &cfg), "an upward flick coasts");
	up = coast(&m, &cfg, &ms, &dx);
	mo_init(&m);
	t = scroll(&m, 0, 1000, 80, +1);
	mo_lift(&m, t, &cfg);
	down = coast(&m, &cfg, &ms, &dx);
	CHECK(up < 0 && down > 0, "it keeps going the way the fingers went");
	CHECK(fabs(fabs(up) - fabs(down)) < 1, "and equally far either way");
}

static void test_no_flick_cases(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t;

	inertial_config_defaults(&cfg);

	mo_init(&m);
	t = scroll(&m, 0, 60, 200, +1);
	CHECK(!mo_lift(&m, t, &cfg), "slow scrolling doesn't coast");

	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	CHECK(!mo_lift(&m, t + 200, &cfg), "fingers that rested before lifting don't coast");

	mo_init(&m);
	CHECK(!mo_lift(&m, 50, &cfg), "a lift with no scrolling before it does nothing");

	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	cfg.enabled = false;
	CHECK(!mo_lift(&m, t, &cfg), "off means no coasting");
}

static void test_speed_is_capped(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	t = scroll(&m, 0, 90000, 100, +1);
	CHECK(mo_lift(&m, t, &cfg), "a wild flick still coasts");
	CHECK(fabs(m.vy - cfg.max_velocity) < 1, "but is capped");
}

static void test_touching_again_stops_it(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t, dx, dy;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	t = scroll(&m, 0, 1200, 100, +1);
	mo_lift(&m, t, &cfg);
	CHECK(mo_step(&m, 0.008, &cfg, &dx, &dy), "coasting");
	mo_cancel(&m);
	CHECK(!mo_step(&m, 0.008, &cfg, &dx, &dy) && dy == 0, "cancelled: nothing more");

	mo_init(&m);
	t = scroll(&m, 0, 1200, 100, +1);
	mo_lift(&m, t, &cfg);
	mo_feed(&m, t + 50, 0, 3);
	CHECK(!m.active, "scrolling again takes over from the coast");
}

static void test_distance_does_not_depend_on_tick_rate(void)
{
	struct inertial_config cfg;
	struct momentum a, b;
	double t, dx, dy, ta = 0, tb = 0;

	inertial_config_defaults(&cfg);
	mo_init(&a);
	t = scroll(&a, 0, 1200, 100, +1);
	mo_lift(&a, t, &cfg);
	b = a;
	while (mo_step(&a, 0.004, &cfg, &dx, &dy))
		ta += dy;
	ta += dy;
	while (mo_step(&b, 0.016, &cfg, &dx, &dy))
		tb += dy;
	tb += dy;
	CHECK(fabs(ta - tb) / ta < 0.05, "a 4 ms tick and a 16 ms tick go the same distance");
}

static void test_conversion_to_wheel(void)
{
	struct inertial_config cfg;
	double rx = 0, ry = 0;
	int hx, hy;

	inertial_config_defaults(&cfg);
	/* This desktop: natural touchpad scrolling, plain mouse. 60 px per notch. */
	cfg.touchpad_natural = true;
	cfg.mouse_natural = false;
	cfg.notch_px = 60;
	cfg.gain = 1.0;

	/* Fingers moved +60 px (scrolling "down" before natural flips it), so the page moved up:
	 * a full notch of wheel-up, positive. */
	mo_to_wheel(&cfg, 0, 60, &rx, &ry, &hx, &hy);
	CHECK(hy == 120 && hx == 0, "60 px of natural touchpad scroll is one wheel-up notch");

	cfg.touchpad_natural = false;
	rx = ry = 0;
	mo_to_wheel(&cfg, 0, 60, &rx, &ry, &hx, &hy);
	CHECK(hy == -120, "without natural scrolling it is one notch the other way");

	cfg.touchpad_natural = true;
	cfg.mouse_natural = true; /* a natural mouse flips the wheel again on the way in */
	rx = ry = 0;
	mo_to_wheel(&cfg, 0, 60, &rx, &ry, &hx, &hy);
	CHECK(hy == -120, "a natural-scrolling mouse is compensated for");

	cfg.mouse_natural = false;
	cfg.mouse_scroll_factor = 0.5; /* the compositor halves wheel scrolling: send twice as much */
	rx = ry = 0;
	mo_to_wheel(&cfg, 0, 60, &rx, &ry, &hx, &hy);
	CHECK(hy == 240, "the mouse scroll factor is compensated for");

	cfg.mouse_scroll_factor = 1.0;
	cfg.gain = 2.0;
	rx = ry = 0;
	mo_to_wheel(&cfg, 0, 60, &rx, &ry, &hx, &hy);
	CHECK(hy == 240, "gain scales the distance");

	cfg.gain = 1.0;
	rx = ry = 0;
	mo_to_wheel(&cfg, 60, 0, &rx, &ry, &hx, &hy);
	CHECK(hx == -120, "sideways is converted too");
}

static void test_small_amounts_add_up(void)
{
	struct inertial_config cfg;
	double rx = 0, ry = 0;
	int hx, hy, sent = 0;

	inertial_config_defaults(&cfg);
	cfg.notch_px = 60;
	for (int i = 0; i < 100; i++) {
		mo_to_wheel(&cfg, 0, 0.3, &rx, &ry, &hx, &hy); /* 0.6 high-res units a step */
		sent += hy;
	}
	/* 100 * 0.3 px = 30 px = half a notch = 60 units, none lost to rounding. */
	CHECK(sent >= 59 && sent <= 60, "fractions are carried, not dropped");
}

static void test_config(void)
{
	struct inertial_config cfg;
	FILE *err = tmpfile();
	FILE *f = tmpfile();
	int problems;

	inertial_config_defaults(&cfg);
	fputs("glide_ms = 600\n# comment\ngain = 1.5\nenabled = no\nbogus = 1\nglide_ms = banana\ngain = 9999\n", f);
	rewind(f);
	problems = inertial_config_parse(f, &cfg, err);
	CHECK(problems == 3, "three bad lines are counted");
	CHECK(cfg.glide_ms == 600 && cfg.gain == 1.5 && !cfg.enabled, "good lines apply");
	fclose(f);
	fclose(err);
}

int main(void)
{
	test_flick_coasts_and_stops();
	test_direction_is_kept();
	test_no_flick_cases();
	test_speed_is_capped();
	test_touching_again_stops_it();
	test_distance_does_not_depend_on_tick_rate();
	test_conversion_to_wheel();
	test_small_amounts_add_up();
	test_config();
	if (failures) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	puts("momentum: all tests passed");
	return 0;
}
