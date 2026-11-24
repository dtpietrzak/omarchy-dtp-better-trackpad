#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "momentum.h"

/* What the on-screen debugger shows. The daemon fills one of these in and writes it
 * out as JSON for the overlay to read; nothing here knows about devices or files, so
 * the formatting is tested with made-up numbers. */

#define STATS_HISTORY 6

struct inertial_stats {
	long long at_ms;      /* wall-clock time of this snapshot, so the overlay can tell it has gone stale */
	const char *state;    /* "idle", "scrolling" or "coasting" */
	double finger_speed;  /* the fingers' own speed right now, px/s, while scrolling (before acceleration) */
	double scroll_speed;  /* the scrolling speed the acceleration makes of it, px/s */
	double events_per_s;  /* touchpad scroll events a second, over the last second */
	double step_raw;      /* the last scroll step as libinput gave it, before the touchpad scroll factor */
	double step_px;       /* ... and in pixels, after it */
	double peak_speed;    /* the fastest the fingers went since this scroll began, px/s */
	int lifts, flicks;

	struct {
		bool any;
		double speed;       /* release speed, px/s */
		double peak;        /* the fastest that scroll went, px/s */
		double gap_ms;      /* from the last scroll step to the lift being reported */
		double duration_ms; /* how long the scroll lasted, first step to last */
		int steps;          /* how many scroll steps it was */
		double scrolled_px; /* how far the fingers scrolled the page in all (the length of the path) */
		double avg_speed;   /* scrolled_px over duration_ms, px/s */
		const char *reason; /* why it did or did not coast */
		int wheel_dir;      /* the way the coast is sent: +1 wheel up (page scrolls up), -1 wheel down, 0 none */
		int finger_dir;     /* the way the fingers were going: +1 up, -1 down, 0 none */
		bool coasted;
		double tau_ms;      /* the time constant chosen for it */
		double total_ms;    /* about how long the whole glide lasts */
		double distance_px; /* how far it moved the page, once finished */
	} last;

	struct {
		double speed;       /* px/s now */
		double elapsed_ms;
		double distance_px; /* moved so far */
		long finger_mm;     /* how far the virtual fingers have moved, mm */
	} coast;

	/* The scroll in progress, while the fingers are down. */
	struct {
		double duration_ms;
		int steps;
		double scrolled_px;
	} current;

	struct {
		double speed;       /* release speed */
		double peak;
		double duration_ms;
		double scrolled_px;
		bool coasted;
	} history[STATS_HISTORY]; /* newest first */
	int nhistory;

	struct inertial_config cfg;
	char device[96];      /* the touchpad being followed */
};

/* Writes the snapshot as one JSON object into buf. Returns its length, or -1 when it
 * does not fit. Always valid JSON: numbers that are not finite are written as 0. */
int stats_json(char *buf, size_t size, const struct inertial_stats *s);

/* A made-up snapshot, for previewing the overlay and for tests. */
void stats_sample(struct inertial_stats *s);
