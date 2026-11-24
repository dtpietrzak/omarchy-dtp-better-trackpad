#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../src/config.h"
#include "../src/momentum.h"
#include "../src/stats.h"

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
	/* With the defaults a 1200 px/s flick uses a time constant of about 500 + 0.134 * 4500 =
	 * 1100 ms, carries about speed * tau, and lasts tau * ln(speed / stop_velocity). */
	CHECK(total > 1100 && total < 1400, "distance is the speed times the time constant");
	CHECK(ms > 3700 && ms < 4400, "it lasts a few time constants");
	CHECK(!m.active, "and has stopped");
	v1 = m.vy;
	CHECK(v1 == 0, "no speed left");
	CHECK(dx == 0, "a vertical flick doesn't drift sideways");
}

/* The time constant (ms) chosen for a flick at `speed` px/s, or -1 if it doesn't coast. */
static double tau_ms_at(const struct inertial_config *cfg, double speed)
{
	struct momentum m;
	double t;

	mo_init(&m);
	t = scroll(&m, 0, speed, 100, +1);
	if (!mo_lift(&m, t, cfg))
		return -1;
	return m.tau * 1000.0;
}

static void test_time_constant_grows_linearly_with_flick_speed(void)
{
	struct inertial_config cfg;
	double slow, mid, fast, beyond, a, b, c;

	inertial_config_defaults(&cfg);
	cfg.glide_min_ms = 500;
	cfg.glide_max_ms = 5000;
	cfg.min_velocity = 200;
	cfg.max_velocity = 4000;

	slow = tau_ms_at(&cfg, 230); /* the speed measured from steps lands a little under what was fed */
	mid = tau_ms_at(&cfg, 2100); /* halfway between 200 and 4000 */
	fast = tau_ms_at(&cfg, 4000);
	beyond = tau_ms_at(&cfg, 30000);
	CHECK(slow > 0 && fabs(slow - 500) < 90, "the gentlest flick uses glide_min_ms");
	CHECK(fabs(mid - 2750) < 150, "a flick halfway up the speeds uses halfway between");
	CHECK(fabs(fast - 5000) < 150, "the hardest flick uses glide_max_ms");
	CHECK(fabs(beyond - 5000) < 150, "faster than that is capped, not longer");
	CHECK(slow < mid && mid < fast, "stronger flicks get a longer time constant");

	/* Equal steps in speed make equal steps in the time constant. */
	a = tau_ms_at(&cfg, 1000);
	b = tau_ms_at(&cfg, 2000);
	c = tau_ms_at(&cfg, 3000);
	CHECK(fabs((b - a) - (c - b)) < 120, "it is a straight line");

	cfg.glide_max_ms = 2000;
	CHECK(fabs(tau_ms_at(&cfg, 4000) - 2000) < 100, "glide_max_ms is the top of the line");
}

static void test_the_coast_follows_its_time_constant(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t, ms, dx, total, tau;

	inertial_config_defaults(&cfg);
	cfg.min_velocity = 200;
	cfg.max_velocity = 4000;
	mo_init(&m);
	t = scroll(&m, 0, 2000, 100, +1);
	mo_lift(&m, t, &cfg);
	tau = m.tau;
	total = coast(&m, &cfg, &ms, &dx);
	/* Distance is the speed times the time constant (less what is left at the end) ... */
	CHECK(fabs(total - 2000 * tau) / (2000 * tau) < 0.12, "distance is speed times the time constant");
	/* ... and it ends when the speed has fallen to stop_velocity: tau * ln(speed / stop). */
	CHECK(fabs(ms / 1000.0 - tau * log(2000.0 / cfg.stop_velocity)) < 0.15, "it lasts tau * ln(speed / stop)");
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

static void test_release_speed_is_known_even_without_a_flick(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	t = scroll(&m, 0, 90, 200, +1);
	CHECK(!mo_lift(&m, t, &cfg), "slow scrolling doesn't coast");
	CHECK(fabs(m.last_speed - 90) < 15, "but its speed is still reported, for calibrating");
	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	mo_lift(&m, t + 200, &cfg);
	CHECK(m.last_speed == 0, "a pause before lifting is a release speed of nothing");
}

static void test_stopping_a_coast_keeps_the_scroll_steps(void)
{
	/* The fingers lifting can touch the pad once more just before the lift is reported. That
	 * stops any coast, but must not erase the speed the fingers had, or the flick that follows
	 * is lost: it only started some of the time. */
	struct inertial_config cfg;
	struct momentum m;
	double t;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	mo_stop(&m);
	CHECK(mo_lift(&m, t, &cfg), "a flick still starts after a stop that came just before it");

	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	mo_cancel(&m);
	CHECK(!mo_lift(&m, t, &cfg), "while cancel really does forget it");
}

static void test_reasons(void)
{
	struct inertial_config cfg;
	struct momentum m;
	double t;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	mo_lift(&m, 50, &cfg);
	CHECK(m.reason == MO_NO_STEPS, "no steps before the lift");
	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	mo_lift(&m, t + 400, &cfg);
	CHECK(m.reason == MO_PAUSED, "fingers that rested");
	mo_init(&m);
	t = scroll(&m, 0, 1, 100, +1);
	mo_lift(&m, t, &cfg);
	CHECK(m.reason == MO_SLOW, "too slow");
	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	mo_lift(&m, t, &cfg);
	CHECK(m.reason == MO_COAST, "a coast says so");
	cfg.enabled = false;
	mo_init(&m);
	mo_lift(&m, 50, &cfg);
	CHECK(m.reason == MO_OFF, "off");
}

static void test_a_late_lift_report_still_coasts(void)
{
	/* libinput reports the lift a little after the last step. That used to throw the flick away
	 * whenever it was more than the 80 ms window, so identical flicks coasted only some of the time. */
	struct inertial_config cfg;
	struct momentum m;
	double t, last;

	inertial_config_defaults(&cfg);
	for (double gap = 5; gap <= 110; gap += 15) {
		mo_init(&m);
		t = scroll(&m, 0, 1500, 100, +1);
		last = t - 8;
		CHECK(mo_lift(&m, last + gap, &cfg), "a lift reported up to ~110 ms after the last step still coasts");
		CHECK(fabs(hypot(m.vx, m.vy) - 1500) < 100, "and its speed doesn't depend on how late the report was");
	}
	mo_init(&m);
	t = scroll(&m, 0, 1500, 100, +1);
	CHECK(!mo_lift(&m, t - 8 + 200, &cfg), "but 200 ms of stillness is the fingers resting");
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

	cfg.reverse = true;
	rx = ry = 0;
	mo_to_wheel(&cfg, 0, 60, &rx, &ry, &hx, &hy);
	CHECK(hy == -120, "reverse sends the coast the other way");
	mo_to_wheel(&cfg, 60, 0, &rx, &ry, &hx, &hy);
	CHECK(hx == 120, "sideways too");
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

static void test_current_speed_while_scrolling(void)
{
	struct inertial_config cfg;
	struct momentum m;

	inertial_config_defaults(&cfg);
	mo_init(&m);
	CHECK(mo_current_speed(&m, &cfg) == 0, "no scrolling, no speed");
	scroll(&m, 0, 1000, 100, +1);
	CHECK(fabs(mo_current_speed(&m, &cfg) - 1000) < 120, "the speed so far, while the fingers are still down");
	CHECK(m.count > 0, "and looking changes nothing");
}

static void test_stats_json(void)
{
	struct inertial_stats st;
	char buf[2048], small[64];
	int n;

	stats_sample(&st);
	n = stats_json(buf, sizeof(buf), &st);
	CHECK(n > 100 && n == (int)strlen(buf), "the sample is written, and its length is right");
	CHECK(strstr(buf, "\"state\":\"coasting\"") != NULL, "state");
	CHECK(strstr(buf, "\"minVelocity\":150") != NULL, "the settings in force");
	CHECK(strstr(buf, "\"history\":[{\"speed\":2410,\"peak\":2890,\"durationMs\":210,\"scrolledPx\":310,\"coasted\":true}") != NULL, "history, newest first");
	CHECK(buf[0] == '{' && buf[n - 1] == '}', "one object");
	CHECK(stats_json(small, sizeof(small), &st) == -1, "a too-small buffer is an error, not a cut-off string");

	st.finger_speed = NAN;
	st.coast.distance_px = INFINITY;
	st.state = "bogus";
	snprintf(st.device, sizeof(st.device), "Pad \"quoted\" \\ and\ttab");
	n = stats_json(buf, sizeof(buf), &st);
	CHECK(strstr(buf, "nan") == NULL && strstr(buf, "inf") == NULL, "numbers that are not finite become 0");
	CHECK(strstr(buf, "\"state\":\"idle\"") != NULL, "an unknown state reads as idle");
	CHECK(strstr(buf, "\"device\":\"Pad \\\"quoted\\\" \\\\ andtab\"") != NULL, "the device name is escaped");
	CHECK(n > 0, "and still fits");
}

static void test_config(void)
{
	struct inertial_config cfg;
	FILE *err = tmpfile();
	FILE *f = tmpfile();
	int problems;

	inertial_config_defaults(&cfg);
	fputs("glide_min_ms = 600\n# comment\ngain = 1.5\nenabled = no\nbogus = 1\nglide_max_ms = banana\ngain = 9999\nglide_ms = 400\n", f);
	rewind(f);
	problems = inertial_config_parse(f, &cfg, err);
	CHECK(problems == 4, "four bad lines are counted, the replaced glide_ms among them");
	CHECK(cfg.glide_min_ms == 600 && cfg.gain == 1.5 && !cfg.enabled, "good lines apply");
	CHECK(cfg.glide_max_ms == 5000, "a bad value leaves the default");
	fclose(f);
	fclose(err);
}

static void test_accel_curve(void)
{
	struct inertial_config cfg;
	FILE *f;

	inertial_config_defaults(&cfg);
	/* The default polynomial, where it rises. */
	CHECK(fabs(accel_speed(&cfg, 30) - 6.38) < 0.01, "30 -> 6.4");
	CHECK(fabs(accel_speed(&cfg, 100) - 147.39) < 0.01, "100 -> 147");
	CHECK(fabs(accel_speed(&cfg, 200) - 438.90) < 0.01, "200 -> 439");
	/* Its falling start is a straight line from 0 to its low point instead. */
	CHECK(fabs(cfg.poly_lo - 14.14) < 0.02, "the low point is found");
	CHECK(accel_speed(&cfg, 0) == 0, "0 -> 0");
	CHECK(accel_speed(&cfg, 7) < accel_speed(&cfg, 14) && accel_speed(&cfg, 14) < 0.1, "rises to the low point");
	/* Capped, and level past its high point instead of falling. */
	CHECK(fabs(accel_speed(&cfg, 250) - 500) < 1e-9, "capped at 500");
	CHECK(fabs(accel_speed(&cfg, 400) - 500) < 1e-9, "past its high point it stays at the cap");
	CHECK(fabs(cfg.poly_hi - 254.38) < 0.02, "the high point is found");
	for (double x = 0; x < 1000; x += 0.5)
		if (accel_speed(&cfg, x + 0.5) < accel_speed(&cfg, x) - 1e-9) {
			CHECK(0, "never falls");
			break;
		}

	/* The points, when there is no polynomial. */
	f = fmemopen((char[]){ "accel_poly = off\naccel_curve = 2:0.5 10:10\naccel_max = 200\n" }, 63, "r");
	CHECK(inertial_config_parse(f, &cfg, stderr) == 0, "points parse");
	fclose(f);
	CHECK(fabs(accel_speed(&cfg, 2) - 0.5) < 1e-9, "2 -> 0.5");
	CHECK(fabs(accel_speed(&cfg, 6) - 5.25) < 1e-9, "6 -> 5.25, in between");
	CHECK(fabs(accel_speed(&cfg, 1) - 0.25) < 1e-9, "1 -> 0.25, on the line from 0");
	CHECK(fabs(accel_speed(&cfg, 20) - 21.875) < 1e-9, "20, along the last line");
	CHECK(fabs(accel_speed(&cfg, 500) - 200) < 1e-9, "capped at 200");
	CHECK(fabs(accel_gain(&cfg, 0) - 0.25) < 1e-9, "gain at rest is the first line's");

	f = fmemopen((char[]){ "accel_poly = 0 2\n" }, 17, "r");
	CHECK(inertial_config_parse(f, &cfg, stderr) == 0, "a polynomial parses");
	fclose(f);
	CHECK(fabs(accel_speed(&cfg, 50) - 100) < 1e-9, "and wins over the points");

	f = fmemopen((char[]){ "accel_poly = off\naccel_curve = 1:1, 4:8\naccel_max = 0\n" }, 57, "r");
	CHECK(inertial_config_parse(f, &cfg, stderr) == 0, "a curve parses");
	fclose(f);
	CHECK(cfg.accel_points == 2 && fabs(accel_speed(&cfg, 10) - (8 + 6 * 7.0 / 3)) < 1e-9, "the parsed curve is used, uncapped");
	f = fmemopen((char[]){ "accel_curve = 5:1 2:3\n" }, 21, "r");
	CHECK(inertial_config_parse(f, &cfg, fopen("/dev/null", "w")) == 1, "finger speeds must rise");
	fclose(f);
	CHECK(cfg.accel_points == 2, "a bad curve keeps the old one");
	f = fmemopen((char[]){ "accel_curve = off\n" }, 18, "r");
	inertial_config_parse(f, &cfg, stderr);
	fclose(f);
	CHECK(cfg.accel_points == 0 && accel_gain(&cfg, 30) == 1.0, "off turns it off");
}

int main(void)
{
	test_accel_curve();
	test_flick_coasts_and_stops();
	test_time_constant_grows_linearly_with_flick_speed();
	test_the_coast_follows_its_time_constant();
	test_direction_is_kept();
	test_no_flick_cases();
	test_release_speed_is_known_even_without_a_flick();
	test_stopping_a_coast_keeps_the_scroll_steps();
	test_reasons();
	test_a_late_lift_report_still_coasts();
	test_speed_is_capped();
	test_touching_again_stops_it();
	test_distance_does_not_depend_on_tick_rate();
	test_conversion_to_wheel();
	test_small_amounts_add_up();
	test_current_speed_while_scrolling();
	test_stats_json();
	test_config();
	if (failures) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	puts("momentum: all tests passed");
	return 0;
}
