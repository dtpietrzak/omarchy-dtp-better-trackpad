/* omarchy-dtp-inertiad: momentum for two-finger touchpad scrolling, for the
 * whole desktop at once, the same in every app.
 *
 * It sits between the touchpad and the compositor: it grabs the touchpad (or
 * the palm-rejection module's virtual one) and copies every event to a virtual
 * touchpad, which is the one the compositor uses. When two fingers lift at the
 * end of a flick, the virtual touchpad doesn't lift them. It keeps two virtual
 * fingers on its surface, moving the way the real ones were going and slowing
 * down, and lifts them once they have come to rest. To libinput, the compositor
 * and every app, that is simply someone scrolling and slowing to a stop: the
 * same input for all of them, with no app treated differently.
 *
 * Apps that coast on their own see the scroll end at rest, so they add nothing.
 * Apps that don't coast get it anyway, because to them it is still scrolling.
 *
 * The virtual touchpad is the real one with room_mm of extra surface around it,
 * so a long glide rarely runs off its edge. If one does, the fingers hold still,
 * lift and land again on the far side, and the glide carries on.
 *
 * If the daemon stops, the kernel drops the grab and the touchpad is stock. */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>
#include <libgen.h>
#include <libinput.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "momentum.h"
#include "stats.h"

#define CONF_DEFAULT "/etc/omarchy-dtp-inertial/inertial.conf"
#define CLONE_SUFFIX " (inertial)"
#define PALM_SUFFIX " (palm rejection)"
#define TICK_NS 8000000L /* 125 frames a second */
#define TICK_MS 8.0
/* Looking for touchpads means opening every input device, which can stall the daemon for
 * tens of milliseconds, and a stall shows as the pointer freezing and lurching. So it only
 * looks when a device appears, a moment later so udev has set it up, or while it has none. */
#define SCAN_DELAY_MS 300.0
#define SCAN_IDLE_MS 500.0
/* After losing the palm-rejection touchpad (it restarts when its settings change), wait this
 * long for it to come back before taking the real touchpad, which it needs to grab. */
#define PALM_WAIT_MS 6000.0
#define STATS_DEFAULT_PATH "/run/omarchy-dtp-inertial/stats.json"
#define STATS_EVERY_MS 33.0
#define EV_RING 256
#define MAX_SLOTS 32
#define NMT (ABS_MAX - ABS_MT_SLOT + 1)
#define FB_MAX 1024
/* The tiny last movement before fingers lift mid-glide, and the gap kept from the room's edge. */
#define NUDGE_MM 0.5
#define EDGE_MM 3.0
/* No virtual frame moves further than this, well under libinput's jump detection. */
#define MAX_STEP_MM 8.0
/* Ending a glide that has run down: hold still for a couple of frames, then lift. */
#define END_SETTLE_MS 16.0
/* A finger whose contact has shrunk below this share of its biggest is lifting. libinput ends
 * a touch on size alone (for Apple touchpads), a frame or two before the touchpad says it lifted,
 * so the lift is held back from there. */
#define LIFT_RATIO 0.4

enum vstate {
	V_PASS,   /* copying the touchpad as it is */
	V_HOLD,   /* fingers lifting at the end of a scroll; the lift is held back while we decide */
	V_COAST,  /* the virtual fingers are gliding */
	V_SETTLE, /* the virtual fingers hold still before they lift */
};

enum settle_why { SETTLE_END, SETTLE_WRAP, SETTLE_CANCEL };

static struct {
	const char *conf_path;
	struct inertial_config cfg;
	struct momentum mo;
	struct libinput *li;
	struct libinput_device *li_dev;
	double li_retry_at;

	/* Where the touches come from: the touchpad, grabbed. */
	int up_fd;
	struct libevdev *up;
	char up_path[64];
	char up_name[256];
	bool up_palm;
	double palm_seen_at;

	/* The virtual touchpad the compositor uses, and what it is showing right now. */
	struct libevdev_uinput *ui;
	char ui_name[300];
	int nslots;
	double res_x, res_y; /* units per mm */
	int min_x, max_x, min_y, max_y; /* the virtual surface, room included */
	bool has_msc;
	int o_slot;
	int o_mt[MAX_SLOTS][NMT];
	int o_abs[ABS_MT_SLOT];
	char o_key[KEY_CNT];
	int o_msc;
	double o_msc_at;

	/* One frame from the touchpad, collected until its SYN_REPORT. */
	struct input_event fb[FB_MAX];
	int nfb;

	/* The virtual fingers. */
	enum vstate vs;
	enum settle_why why;
	double hold_since, settle_until;
	int held_tid[2]; /* the two contacts whose lift is being held back */
	int vslot[2];
	double vx[2], vy[2];
	int vsave[2][NMT];
	double dir_x, dir_y;
	int next_tid;
	bool scroll_active;
	int size_code; /* ABS_MT_TOUCH_MAJOR, or ABS_MT_PRESSURE, or 0 */
	int size_tid[MAX_SLOTS];
	int size_max[MAX_SLOTS];
	int size_peak[MAX_SLOTS][5]; /* each size axis's biggest, for the current touch in that slot */

	/* Scroll acceleration: while two fingers are down, the virtual touchpad shows them
	 * displaced by this offset, which grows by how much faster (or slower) they are made. */
	double off_x, off_y;
	bool a_have;
	double a_cx, a_cy;
	int a_ids[2];
	struct { double t, dx, dy; } a_ring[64];
	int a_head, a_count;
	double a_in, a_out; /* the finger speed and the scrolling speed it made, px/s */
	double a_seen;

	/* How far the fingers move for a pixel of scrolling, measured from each scroll. */
	double mm_per_px;
	bool mm_measured;
	double g_mm, g_px;

	int tfd;
	bool ticking;
	double last_tick;
	double total_x, total_y, total_mm;
	double flick_speed;

	/* for the on-screen debugger */
	const char *stats_path;
	bool stats_written;
	double last_stats_write;
	struct inertial_stats stats;
	double last_scroll_ms;
	double last_step_t;
	double step_raw, step_px, peak;
	bool g_active;
	double g_start_t, g_path_px;
	int g_steps;
	double ev_times[EV_RING];
	int ev_head;
	double coast_started;
} S = { .tfd = -1, .up_fd = -1 };

static double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static bool has_suffix(const char *s, const char *suffix)
{
	size_t a = strlen(s), b = strlen(suffix);

	return a >= b && !strcmp(s + a - b, suffix);
}

/* ---- What the virtual touchpad shows --------------------------------------------- */

static int mt(int s, int code)
{
	return S.o_mt[s][code - ABS_MT_SLOT];
}

/* Every event to the virtual touchpad goes through here, so we always know what it shows. */
static void out_ev(unsigned type, unsigned code, int value)
{
	if (!S.ui)
		return;
	if (type == EV_ABS) {
		if (code == ABS_MT_SLOT)
			S.o_slot = value;
		else if (code > ABS_MT_SLOT && code <= ABS_MAX) {
			if (S.o_slot >= 0 && S.o_slot < MAX_SLOTS)
				S.o_mt[S.o_slot][code - ABS_MT_SLOT] = value;
		} else if (code < ABS_MT_SLOT)
			S.o_abs[code] = value;
	} else if (type == EV_KEY && code < KEY_CNT) {
		S.o_key[code] = value != 0;
	} else if (type == EV_MSC && code == MSC_TIMESTAMP) {
		S.o_msc = value;
		S.o_msc_at = now_ms();
	}
	libevdev_uinput_write_event(S.ui, type, code, value);
}

static void out_slot(int s)
{
	if (S.o_slot != s)
		out_ev(EV_ABS, ABS_MT_SLOT, s);
}

/* The end of a frame we made up: back on the slot the touchpad itself is on (its next frame
 * only names the slot when it changes), with a timestamp carrying on from its own. */
static void out_frame(void)
{
	if (S.up)
		out_slot(libevdev_get_current_slot(S.up));
	if (S.has_msc)
		out_ev(EV_MSC, MSC_TIMESTAMP, S.o_msc + (int)((now_ms() - S.o_msc_at) * 1000.0));
	out_ev(EV_SYN, SYN_REPORT, 0);
}

static int out_contacts(void)
{
	int n = 0;

	for (int s = 0; s < S.nslots; s++)
		if (mt(s, ABS_MT_TRACKING_ID) >= 0)
			n++;
	return n;
}

static int real_contacts(void)
{
	int n = 0;

	for (int s = 0; s < S.nslots; s++)
		if (libevdev_get_slot_value(S.up, s, ABS_MT_TRACKING_ID) >= 0)
			n++;
	return n;
}

static int clamp_x(double v)
{
	return (int)lround(fmax(S.min_x, fmin(S.max_x, v)));
}

static int clamp_y(double v)
{
	return (int)lround(fmax(S.min_y, fmin(S.max_y, v)));
}

/* The centroid of the real touchpad's contacts, if it has exactly two. */
static bool real_centroid(double *cx, double *cy, int ids[2])
{
	int n = 0;

	*cx = *cy = 0;
	for (int s = 0; s < S.nslots; s++) {
		int tid = libevdev_get_slot_value(S.up, s, ABS_MT_TRACKING_ID);

		/* Palms tagged by palm rejection don't count: libinput ignores them too. */
		if (tid < 0 || (libevdev_has_event_code(S.up, EV_ABS, ABS_MT_TOOL_TYPE) &&
				 libevdev_get_slot_value(S.up, s, ABS_MT_TOOL_TYPE) == MT_TOOL_PALM))
			continue;
		if (n < 2)
			ids[n] = tid;
		*cx += libevdev_get_slot_value(S.up, s, ABS_MT_POSITION_X);
		*cy += libevdev_get_slot_value(S.up, s, ABS_MT_POSITION_Y);
		n++;
	}
	if (n != 2)
		return false;
	*cx /= 2;
	*cy /= 2;
	return true;
}

/* Two fingers moved: speed them up or slow them down by the acceleration curve, by moving the
 * offset the virtual touchpad shows them at. The speed is the average over accel_window_ms. */
static void accel_update(void)
{
	double cx, cy, t = now_ms();
	int ids[2];
	bool two = real_centroid(&cx, &cy, ids);

	if (S.cfg.accel_points > 0 && two && S.a_have && ids[0] == S.a_ids[0] && ids[1] == S.a_ids[1]) {
		double dx = (cx - S.a_cx) / S.res_x, dy = (cy - S.a_cy) / S.res_y, sx = 0, sy = 0, oldest = t, span, g;
		int n = 0;

		S.a_ring[S.a_head].t = t;
		S.a_ring[S.a_head].dx = dx;
		S.a_ring[S.a_head].dy = dy;
		S.a_head = (S.a_head + 1) % 64;
		if (S.a_count < 64)
			S.a_count++;
		for (int i = 0; i < S.a_count; i++) {
			int k = (S.a_head - 1 - i + 64) % 64;

			if (t - S.a_ring[k].t > S.cfg.accel_window_ms)
				break;
			sx += S.a_ring[k].dx;
			sy += S.a_ring[k].dy;
			oldest = S.a_ring[k].t;
			n++;
		}
		/* n frames cover n intervals; never less than two frames' worth. */
		span = fmax(n > 1 ? (t - oldest) * n / (n - 1) : TICK_MS, 2 * TICK_MS) / 1000.0;
		S.a_in = hypot(sx, sy) / span / S.mm_per_px;
		g = accel_gain(&S.cfg, S.a_in);
		S.a_out = S.a_in * g;
		S.a_seen = t;
		S.off_x += dx * (g - 1) * S.res_x;
		S.off_y += dy * (g - 1) * S.res_y;
	} else if (!two) {
		S.a_count = 0;
	}
	S.a_have = two;
	S.a_cx = cx;
	S.a_cy = cy;
	S.a_ids[0] = ids[0];
	S.a_ids[1] = ids[1];
}

/* The axes libinput may end a touch on when they get small. */
static const int size_codes[5] = { ABS_MT_TOUCH_MAJOR, ABS_MT_TOUCH_MINOR, ABS_MT_WIDTH_MAJOR, ABS_MT_WIDTH_MINOR,
				   ABS_MT_PRESSURE };

static bool is_size_code(int code)
{
	for (int i = 0; i < 5; i++)
		if (size_codes[i] == code)
			return true;
	return false;
}

/* Keep each real contact's biggest size; true when one is shrinking away, about to lift. */
static bool track_lifting(void)
{
	bool lifting = false;

	for (int s = 0; s < S.nslots; s++) {
		int tid = libevdev_get_slot_value(S.up, s, ABS_MT_TRACKING_ID);
		int size = S.size_code ? libevdev_get_slot_value(S.up, s, S.size_code) : 0;

		if (tid < 0) {
			S.size_tid[s] = -1;
			continue;
		}
		if (tid != S.size_tid[s]) {
			S.size_tid[s] = tid;
			S.size_max[s] = 0;
			memset(S.size_peak[s], 0, sizeof(S.size_peak[s]));
		}
		for (int i = 0; i < 5; i++) {
			int v;

			if (!libevdev_has_event_code(S.up, EV_ABS, size_codes[i]))
				continue;
			v = libevdev_get_slot_value(S.up, s, size_codes[i]);
			if (v > S.size_peak[s][i])
				S.size_peak[s][i] = v;
		}
		if (!S.size_code)
			continue;
		if (size > S.size_max[s])
			S.size_max[s] = size;
		if (S.size_max[s] > 0 && size < LIFT_RATIO * S.size_max[s])
			lifting = true;
	}
	return lifting;
}

static void resync(void);

/* Lift everything the virtual touchpad shows, then show the real touchpad as it is: whatever
 * is still down arrives as a new touch, so it can't carry on the scroll it was part of. */
static void handover(void)
{
	for (int s = 0; s < S.nslots; s++) {
		if (mt(s, ABS_MT_TRACKING_ID) < 0)
			continue;
		out_slot(s);
		out_ev(EV_ABS, ABS_MT_TRACKING_ID, -1);
	}
	for (unsigned k = BTN_TOOL_FINGER; k <= BTN_TOOL_QUADTAP; k++)
		if (S.o_key[k])
			out_ev(EV_KEY, k, 0);
	if (S.o_key[BTN_TOUCH])
		out_ev(EV_KEY, BTN_TOUCH, 0);
	out_frame();
	S.off_x = S.off_y = 0;
	resync();
}

/* Make the virtual touchpad show exactly what the real one does now. */
static void resync(void)
{
	for (unsigned c = 0; c < KEY_CNT; c++) {
		int v;

		if (!libevdev_has_event_code(S.up, EV_KEY, c))
			continue;
		v = libevdev_get_event_value(S.up, EV_KEY, c) != 0;
		if (v != S.o_key[c])
			out_ev(EV_KEY, c, v);
	}
	for (int s = 0; s < S.nslots; s++) {
		int tid = libevdev_get_slot_value(S.up, s, ABS_MT_TRACKING_ID);

		if (tid != mt(s, ABS_MT_TRACKING_ID)) {
			out_slot(s);
			out_ev(EV_ABS, ABS_MT_TRACKING_ID, tid);
		}
		if (tid < 0)
			continue;
		for (int c = ABS_MT_SLOT + 1; c <= ABS_MAX; c++) {
			int v;

			if (c == ABS_MT_TRACKING_ID || !libevdev_has_event_code(S.up, EV_ABS, c))
				continue;
			v = libevdev_get_slot_value(S.up, s, c);
			if (c == ABS_MT_POSITION_X)
				v = clamp_x(v + S.off_x);
			else if (c == ABS_MT_POSITION_Y)
				v = clamp_y(v + S.off_y);
			if (v != mt(s, c)) {
				out_slot(s);
				out_ev(EV_ABS, c, v);
			}
		}
	}
	for (int c = 0; c < ABS_MT_SLOT; c++) {
		int v;

		if (!libevdev_has_event_code(S.up, EV_ABS, c))
			continue;
		v = libevdev_get_event_value(S.up, EV_ABS, c);
		if (c == ABS_X)
			v = clamp_x(v + S.off_x);
		else if (c == ABS_Y)
			v = clamp_y(v + S.off_y);
		if (v != S.o_abs[c])
			out_ev(EV_ABS, c, v);
	}
	out_frame();
	if (real_contacts() == 0 && out_contacts() == 0)
		S.off_x = S.off_y = 0;
	S.a_have = false;
}

/* The centroid of the two contacts the virtual touchpad shows, if it shows exactly two. */
static bool centroid(double *cx, double *cy, int ids[2])
{
	int n = 0;

	*cx = *cy = 0;
	for (int s = 0; s < S.nslots; s++) {
		if (mt(s, ABS_MT_TRACKING_ID) < 0)
			continue;
		if (n < 2)
			ids[n] = mt(s, ABS_MT_TRACKING_ID);
		*cx += mt(s, ABS_MT_POSITION_X);
		*cy += mt(s, ABS_MT_POSITION_Y);
		n++;
	}
	if (n != 2)
		return false;
	*cx /= 2;
	*cy /= 2;
	return true;
}

/* Copy the frame from the touchpad as it is, and measure how far two scrolling fingers moved. */
static void forward_frame(void)
{
	double cx0, cy0, cx1, cy1;
	int ids0[2], ids1[2];
	bool two0 = centroid(&cx0, &cy0, ids0), two1;

	/* During a two-finger scroll each finger is shown at the biggest it has been in this touch,
	 * so libinput can't end it on size as it lifts. It ends when the finger lifts, which is
	 * the lift we hold back. Otherwise it sees one finger for a frame, which moves the pointer. */
	bool hold_size = S.scroll_active && out_contacts() == 2;

	accel_update();
	for (int i = 0; i < S.nfb; i++) {
		const struct input_event *e = &S.fb[i];

		if (e->type == EV_SYN)
			continue;
		if (e->type == EV_ABS && is_size_code(e->code))
			continue; /* written below */
		/* Positions are written below, from the real ones plus the offset. */
		if (e->type == EV_ABS && (e->code == ABS_MT_POSITION_X || e->code == ABS_MT_POSITION_Y ||
					  e->code == ABS_X || e->code == ABS_Y))
			continue;
		out_ev(e->type, e->code, e->value);
	}
	for (int s = 0; s < S.nslots; s++) {
		if (libevdev_get_slot_value(S.up, s, ABS_MT_TRACKING_ID) < 0)
			continue;
		out_slot(s);
		for (int i = 0; i < 5; i++) {
			int v;

			if (!libevdev_has_event_code(S.up, EV_ABS, size_codes[i]))
				continue;
			v = libevdev_get_slot_value(S.up, s, size_codes[i]);
			if (hold_size && S.size_peak[s][i] > v)
				v = S.size_peak[s][i];
			out_ev(EV_ABS, size_codes[i], v);
		}
		out_ev(EV_ABS, ABS_MT_POSITION_X, clamp_x(libevdev_get_slot_value(S.up, s, ABS_MT_POSITION_X) + S.off_x));
		out_ev(EV_ABS, ABS_MT_POSITION_Y, clamp_y(libevdev_get_slot_value(S.up, s, ABS_MT_POSITION_Y) + S.off_y));
	}
	if (libevdev_has_event_code(S.up, EV_ABS, ABS_X)) {
		out_ev(EV_ABS, ABS_X, clamp_x(libevdev_get_event_value(S.up, EV_ABS, ABS_X) + S.off_x));
		out_ev(EV_ABS, ABS_Y, clamp_y(libevdev_get_event_value(S.up, EV_ABS, ABS_Y) + S.off_y));
	}
	out_slot(libevdev_get_current_slot(S.up));
	out_ev(EV_SYN, SYN_REPORT, 0);
	/* Nothing touching: the next touch starts where it really is. */
	if (real_contacts() == 0)
		S.off_x = S.off_y = 0;
	two1 = centroid(&cx1, &cy1, ids1);
	if (two0 && two1 && ids0[0] == ids1[0] && ids0[1] == ids1[1] && S.scroll_active)
		S.g_mm += hypot((cx1 - cx0) / S.res_x, (cy1 - cy0) / S.res_y);
}

/* ---- The virtual fingers ---------------------------------------------------------- */

static const unsigned tool_keys[] = { BTN_TOUCH, BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP,
				       BTN_TOOL_QUADTAP, BTN_TOOL_QUINTTAP };

static void move_virtual(double dx_mm, double dy_mm)
{
	for (int i = 0; i < 2; i++) {
		S.vx[i] += dx_mm * S.res_x;
		S.vy[i] += dy_mm * S.res_y;
		out_slot(S.vslot[i]);
		out_ev(EV_ABS, ABS_MT_POSITION_X, (int)lround(S.vx[i]));
		out_ev(EV_ABS, ABS_MT_POSITION_Y, (int)lround(S.vy[i]));
	}
	if (libevdev_has_event_code(S.up, EV_ABS, ABS_X)) {
		out_ev(EV_ABS, ABS_X, (int)lround(S.vx[0]));
		out_ev(EV_ABS, ABS_Y, (int)lround(S.vy[0]));
	}
	out_frame();
	S.total_mm += hypot(dx_mm, dy_mm);
}

static void lift_virtual(void)
{
	for (int i = 0; i < 2; i++) {
		out_slot(S.vslot[i]);
		out_ev(EV_ABS, ABS_MT_TRACKING_ID, -1);
	}
	for (size_t k = 0; k < sizeof(tool_keys) / sizeof(tool_keys[0]); k++)
		if (S.o_key[tool_keys[k]])
			out_ev(EV_KEY, tool_keys[k], 0);
	out_frame();
}

/* Put the two virtual fingers down again where vx, vy say, as they were before. */
static void place_virtual(void)
{
	const struct input_absinfo *ti = libevdev_get_abs_info(S.up, ABS_MT_TRACKING_ID);
	int tmax = ti && ti->maximum > 0 ? ti->maximum : 65535;

	for (int i = 0; i < 2; i++) {
		out_slot(S.vslot[i]);
		/* Far from the touchpad's own ids, which start small. */
		S.next_tid = (S.next_tid + 1) % (tmax + 1);
		if (S.next_tid < tmax / 2)
			S.next_tid = tmax / 2;
		out_ev(EV_ABS, ABS_MT_TRACKING_ID, S.next_tid);
		for (int c = ABS_MT_SLOT + 1; c <= ABS_MAX; c++) {
			int v;

			if (c == ABS_MT_TRACKING_ID || !libevdev_has_event_code(S.up, EV_ABS, c))
				continue;
			v = S.vsave[i][c - ABS_MT_SLOT];
			if (c == ABS_MT_POSITION_X)
				v = (int)lround(S.vx[i]);
			else if (c == ABS_MT_POSITION_Y)
				v = (int)lround(S.vy[i]);
			out_ev(EV_ABS, c, v);
		}
	}
	if (libevdev_has_event_code(S.up, EV_KEY, BTN_TOUCH))
		out_ev(EV_KEY, BTN_TOUCH, 1);
	if (libevdev_has_event_code(S.up, EV_KEY, BTN_TOOL_DOUBLETAP))
		out_ev(EV_KEY, BTN_TOOL_DOUBLETAP, 1);
	if (libevdev_has_event_code(S.up, EV_ABS, ABS_X)) {
		out_ev(EV_ABS, ABS_X, (int)lround(S.vx[0]));
		out_ev(EV_ABS, ABS_Y, (int)lround(S.vy[0]));
	}
	out_frame();
}

/* Shift the fingers to the far side of the room on each axis they ran out of. */
static void wrap_virtual(void)
{
	double ex = EDGE_MM * S.res_x, ey = EDGE_MM * S.res_y;
	double lo_x = fmin(S.vx[0], S.vx[1]), hi_x = fmax(S.vx[0], S.vx[1]);
	double lo_y = fmin(S.vy[0], S.vy[1]), hi_y = fmax(S.vy[0], S.vy[1]);
	double sx = 0, sy = 0;

	if (hi_x > S.max_x - 2 * ex || lo_x < S.min_x + 2 * ex)
		sx = S.dir_x > 0 ? (S.min_x + ex) - lo_x : (S.max_x - ex) - hi_x;
	if (hi_y > S.max_y - 2 * ey || lo_y < S.min_y + 2 * ey)
		sy = S.dir_y > 0 ? (S.min_y + ey) - lo_y : (S.max_y - ey) - hi_y;
	for (int i = 0; i < 2; i++) {
		S.vx[i] += sx;
		S.vy[i] += sy;
	}
}

static bool would_leave_room(double dx_mm, double dy_mm)
{
	double ex = EDGE_MM * S.res_x, ey = EDGE_MM * S.res_y;

	for (int i = 0; i < 2; i++) {
		double x = S.vx[i] + dx_mm * S.res_x, y = S.vy[i] + dy_mm * S.res_y;

		if (x < S.min_x + ex || x > S.max_x - ex || y < S.min_y + ey || y > S.max_y - ey)
			return true;
	}
	return false;
}

/* ---- The on-screen debugger's numbers --------------------------------------------- */

static void note_scroll_event(void)
{
	double t = now_ms();

	S.last_scroll_ms = t;
	S.ev_times[S.ev_head] = t;
	S.ev_head = (S.ev_head + 1) % EV_RING;
}

static double events_per_second(double t)
{
	int n = 0;

	for (int i = 0; i < EV_RING; i++)
		if (S.ev_times[i] > 0 && t - S.ev_times[i] <= 1000.0)
			n++;
	return n;
}

static void note_lift(double speed, bool coasted, double lift_t)
{
	struct inertial_stats *st = &S.stats;

	st->lifts++;
	if (coasted)
		st->flicks++;
	st->last.any = true;
	st->last.speed = speed;
	st->last.coasted = coasted;
	st->last.peak = S.peak;
	st->last.reason = mo_reason_text(S.mo.reason);
	{
		/* libinput's plain values: the fingers went up when vy is negative. */
		double vy = coasted ? S.mo.vy : 0;
		int fingers = vy > 0 ? -1 : vy < 0 ? 1 : 0;

		st->last.finger_dir = fingers;
		st->last.wheel_dir = S.cfg.touchpad_natural ? -fingers : fingers;
	}
	st->last.gap_ms = S.last_step_t > 0 ? lift_t - S.last_step_t : 0;
	st->last.duration_ms = S.g_active ? S.last_step_t - S.g_start_t : 0;
	st->last.steps = S.g_active ? S.g_steps : 0;
	st->last.scrolled_px = S.g_active ? S.g_path_px : 0;
	st->last.avg_speed = st->last.duration_ms > 0 ? st->last.scrolled_px / (st->last.duration_ms / 1000.0) : 0;
	S.g_active = false;
	S.peak = 0;
	st->last.tau_ms = coasted ? S.mo.tau * 1000.0 : 0;
	st->last.total_ms = coasted ? S.mo.tau * 1000.0 * log(fmax(speed, 1.0) / fmax(S.cfg.stop_velocity, 1e-6)) : 0;
	st->last.distance_px = 0;
	memmove(&st->history[1], &st->history[0], sizeof(st->history[0]) * (STATS_HISTORY - 1));
	st->history[0].speed = speed;
	st->history[0].peak = st->last.peak;
	st->history[0].duration_ms = st->last.duration_ms;
	st->history[0].scrolled_px = st->last.scrolled_px;
	st->history[0].coasted = coasted;
	if (st->nhistory < STATS_HISTORY)
		st->nhistory++;
}

/* Write the numbers where the overlay reads them: a new file moved into place, so it never
 * reads half of one. Only when `overlay` is on, and not more than ~30 times a second. */
static void write_stats(bool force)
{
	char buf[2048], tmp[300];
	struct inertial_stats st = S.stats;
	struct timespec wall;
	double t = now_ms();
	int len, fd;

	if (!S.cfg.overlay) {
		if (S.stats_written) {
			unlink(S.stats_path);
			S.stats_written = false;
		}
		return;
	}
	if (!force && t - S.last_stats_write < STATS_EVERY_MS)
		return;
	S.last_stats_write = t;

	clock_gettime(CLOCK_REALTIME, &wall);
	st.at_ms = wall.tv_sec * 1000LL + wall.tv_nsec / 1000000;
	st.cfg = S.cfg;
	st.state = S.ticking ? "coasting" : (t - S.last_scroll_ms < 200.0 ? "scrolling" : "idle");
	/* The fingers' own speed, before the acceleration, and the scrolling it makes. */
	st.finger_speed = !S.ticking && t - S.a_seen < 200.0 ? S.a_in : 0;
	st.scroll_speed = !S.ticking && t - S.a_seen < 200.0 ? S.a_out : 0;
	st.events_per_s = events_per_second(t);
	st.step_raw = S.step_raw;
	st.step_px = S.step_px;
	st.peak_speed = S.peak;
	if (S.g_active) {
		st.current.duration_ms = S.last_step_t - S.g_start_t;
		st.current.steps = S.g_steps;
		st.current.scrolled_px = S.g_path_px;
	}
	if (S.ticking) {
		st.coast.speed = hypot(S.mo.vx, S.mo.vy);
		st.coast.elapsed_ms = t - S.coast_started;
		st.coast.distance_px = hypot(S.total_x, S.total_y);
		st.coast.finger_mm = lround(S.total_mm);
	}
	snprintf(st.device, sizeof(st.device), "%.95s", S.up ? S.up_name : "no touchpad found");

	len = stats_json(buf, sizeof(buf), &st);
	if (len < 0)
		return;
	snprintf(tmp, sizeof(tmp), "%s.tmp", S.stats_path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	if (write(fd, buf, len) == len && close(fd) == 0 && rename(tmp, S.stats_path) == 0)
		S.stats_written = true;
	else
		unlink(tmp);
}

/* ---- Gliding ------------------------------------------------------------------------ */

static void set_ticking(bool on)
{
	struct itimerspec spec = { 0 };

	if (on == S.ticking)
		return;
	if (on) {
		spec = (struct itimerspec){ .it_interval = { 0, TICK_NS }, .it_value = { 0, TICK_NS } };
		S.last_tick = now_ms();
	}
	S.ticking = on;
	timerfd_settime(S.tfd, 0, &spec, NULL);
}

static void begin_settle(enum settle_why why, const char *what)
{
	if (why != SETTLE_WRAP) {
		mo_stop(&S.mo);
		S.stats.last.distance_px = hypot(S.total_x, S.total_y);
		if (S.cfg.debug)
			printf("coast %s: moved %.0f px, virtual fingers %.0f mm\n", what, hypot(S.total_x, S.total_y), S.total_mm);
	} else if (S.cfg.debug) {
		printf("coast reached the edge of the room after %.0f mm; picking the fingers up\n", S.total_mm);
	}
	S.why = why;
	S.vs = V_SETTLE;
	S.settle_until = now_ms() + (why == SETTLE_END ? END_SETTLE_MS : S.cfg.settle_ms);
}

/* The settle is over: lift the virtual fingers, and land them again if the glide goes on. */
static void finish_settle(void)
{
	if (S.why != SETTLE_END)
		move_virtual(S.dir_x * NUDGE_MM, S.dir_y * NUDGE_MM);
	lift_virtual();
	if (S.why == SETTLE_WRAP && S.mo.active) {
		wrap_virtual();
		place_virtual();
		S.vs = V_COAST;
		S.last_tick = now_ms();
		return;
	}
	S.vs = V_PASS;
	set_ticking(false);
	resync();
}

static void tick(void)
{
	uint64_t expirations;
	double t = now_ms(), dt = (t - S.last_tick) / 1000.0, dx, dy, mx, my, m;
	bool more;

	if (read(S.tfd, &expirations, sizeof(expirations)) < 0)
		return;
	S.last_tick = t;
	if (S.vs == V_SETTLE) {
		if (t >= S.settle_until)
			finish_settle();
		write_stats(false);
		return;
	}
	if (S.vs != V_COAST) {
		set_ticking(false);
		return;
	}
	more = mo_step(&S.mo, dt, &S.cfg, &dx, &dy);
	S.total_x += dx;
	S.total_y += dy;
	mx = dx * S.cfg.gain * S.mm_per_px;
	my = dy * S.cfg.gain * S.mm_per_px;
	m = hypot(mx, my);
	if (m > MAX_STEP_MM) {
		mx *= MAX_STEP_MM / m;
		my *= MAX_STEP_MM / m;
	}
	if (m > 0) {
		S.dir_x = mx / hypot(mx, my);
		S.dir_y = my / hypot(mx, my);
	}
	if (would_leave_room(mx, my)) {
		begin_settle(SETTLE_WRAP, "edge");
	} else {
		move_virtual(mx, my);
		if (!more)
			begin_settle(SETTLE_END, "ended");
	}
	write_stats(false);
}

static void start_coast(void)
{
	int n = 0;

	for (int s = 0; s < S.nslots && n < 2; s++) {
		if (mt(s, ABS_MT_TRACKING_ID) < 0)
			continue;
		S.vslot[n] = s;
		S.vx[n] = mt(s, ABS_MT_POSITION_X);
		S.vy[n] = mt(s, ABS_MT_POSITION_Y);
		memcpy(S.vsave[n], S.o_mt[s], sizeof(S.vsave[n]));
		n++;
	}
	S.total_x = S.total_y = S.total_mm = 0;
	S.coast_started = now_ms();
	S.dir_x = S.dir_y = 0;
	S.vs = V_COAST;
	set_ticking(true);
}

/* Both fingers are off the touchpad, and the virtual one still shows them down. */
static void decide(void)
{
	double lift_t = S.hold_since;
	bool coast;

	/* Fingers per pixel, from this scroll, so the glide carries on at the fingers' own pace
	 * whatever libinput and the compositor make of a millimetre. */
	if (S.g_px > 30 && S.g_mm > 3) {
		double k = S.g_mm / S.g_px;

		S.mm_per_px = S.mm_measured ? 0.5 * S.mm_per_px + 0.5 * k : k;
		S.mm_measured = true;
	}
	S.g_mm = S.g_px = 0;

	coast = mo_lift(&S.mo, lift_t, &S.cfg) && out_contacts() == 2;
	S.flick_speed = hypot(S.mo.vx, S.mo.vy);
	note_lift(S.mo.last_speed, coast, lift_t);
	if (coast) {
		if (S.cfg.debug)
			printf("flick: %.0f px/s (v %.0f, h %.0f), time constant %.0f ms, about %.0f ms in all, %.3f mm/px\n",
			       S.flick_speed, S.mo.vy, S.mo.vx, S.mo.tau * 1000.0,
			       S.mo.tau * 1000.0 * log(fmax(S.flick_speed, 1.0) / fmax(S.cfg.stop_velocity, 1e-6)),
			       S.mm_per_px);
		start_coast();
	} else {
		if (S.cfg.debug)
			printf("lift: %.0f px/s, no coast (%s)\n", S.mo.last_speed, mo_reason_text(S.mo.reason));
		S.vs = V_PASS;
		resync();
	}
}

/* ---- libinput, reading the virtual touchpad the way the compositor does ------------- */

static int open_restricted(const char *path, int flags, void *user)
{
	int fd = open(path, flags | O_CLOEXEC);

	return fd < 0 ? -errno : fd;
}

static void close_restricted(int fd, void *user)
{
	close(fd);
}

static const struct libinput_interface iface = { open_restricted, close_restricted };

static void handle_libinput(void)
{
	struct libinput_event *ev;

	if (!S.li)
		return;
	libinput_dispatch(S.li);
	while ((ev = libinput_get_event(S.li))) {
		enum libinput_event_type type = libinput_event_get_type(ev);

		if (type == LIBINPUT_EVENT_POINTER_SCROLL_FINGER) {
			struct libinput_event_pointer *p = libinput_event_get_pointer_event(ev);
			double t = libinput_event_pointer_get_time_usec(p) / 1000.0, dx = 0, dy = 0;
			bool ours = S.vs == V_COAST || S.vs == V_SETTLE;

			if (libinput_event_pointer_has_axis(p, LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL))
				dy = libinput_event_pointer_get_scroll_value(p, LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL);
			if (libinput_event_pointer_has_axis(p, LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL))
				dx = libinput_event_pointer_get_scroll_value(p, LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL);
			if (dx == 0 && dy == 0) {
				/* The scroll ended without us: a third finger, say. Start over. */
				if (!ours && S.vs == V_PASS && S.scroll_active)
					mo_cancel(&S.mo);
				S.scroll_active = false;
			} else if (!ours) {
				bool was = S.scroll_active;

				S.scroll_active = true;
				mo_feed(&S.mo, t, dx * S.cfg.touchpad_scroll_factor, dy * S.cfg.touchpad_scroll_factor);
				note_scroll_event();
				S.last_step_t = t;
				S.step_raw = hypot(dx, dy);
				S.step_px = S.step_raw * S.cfg.touchpad_scroll_factor;
				if (was)
					S.g_px += S.step_px;
				if (!S.g_active) {
					S.g_active = true;
					S.g_start_t = t;
					S.g_steps = 0;
					S.g_path_px = 0;
				}
				S.g_steps++;
				S.g_path_px += S.step_px;
				{
					double now_speed = mo_current_speed(&S.mo, &S.cfg);

					if (now_speed > S.peak)
						S.peak = now_speed;
				}
			} else {
				S.scroll_active = true;
			}
		} else if (type == LIBINPUT_EVENT_DEVICE_ADDED) {
			/* The plain values, whatever libinput defaults to here: the glide works in
			 * the fingers' own directions, and the compositor applies natural scrolling. */
			struct libinput_device *dev = libinput_event_get_device(ev);

			if (libinput_device_config_scroll_has_natural_scroll(dev))
				libinput_device_config_scroll_set_natural_scroll_enabled(dev, 0);
		}
		libinput_event_destroy(ev);
	}
}

/* Our libinput reads the virtual touchpad, once udev has set it up. */
static void attach_libinput(void)
{
	const char *node;

	if (S.li_dev || !S.ui || now_ms() < S.li_retry_at)
		return;
	node = libevdev_uinput_get_devnode(S.ui);
	if (node)
		S.li_dev = libinput_path_add_device(S.li, node);
	if (S.li_dev) {
		libinput_device_ref(S.li_dev);
		printf("watching %s through libinput\n", node);
	} else {
		S.li_retry_at = now_ms() + 250;
	}
}

/* ---- Devices ------------------------------------------------------------------------ */

static bool is_touchpad(struct libevdev *dev)
{
	return libevdev_has_event_code(dev, EV_ABS, ABS_MT_POSITION_X) &&
	       libevdev_has_event_code(dev, EV_ABS, ABS_MT_POSITION_Y) &&
	       libevdev_has_event_code(dev, EV_ABS, ABS_MT_TRACKING_ID) &&
	       libevdev_has_event_code(dev, EV_KEY, BTN_TOOL_FINGER) &&
	       libevdev_has_property(dev, INPUT_PROP_POINTER) && !libevdev_has_property(dev, INPUT_PROP_DIRECT) &&
	       !has_suffix(libevdev_get_name(dev), CLONE_SUFFIX);
}

static bool is_external(struct libevdev *dev)
{
	int bus = libevdev_get_id_bustype(dev);

	return bus == BUS_USB || bus == BUS_BLUETOOTH;
}

/* The best touchpad to sit on: palm rejection's virtual one, else the built-in one, else any.
 * 0 is none. */
static int rank(struct libevdev *dev)
{
	if (!is_touchpad(dev))
		return 0;
	if (has_suffix(libevdev_get_name(dev), PALM_SUFFIX))
		return 3;
	return is_external(dev) ? 1 : 2;
}

static int best_touchpad(char *path_out, size_t n, bool list)
{
	struct dirent **names;
	int count = scandir("/dev/input", &names, NULL, versionsort), best = 0;

	for (int i = 0; i < count; i++) {
		char path[64];
		struct libevdev *dev = NULL;
		int fd, r;

		if (strncmp(names[i]->d_name, "event", 5) || strlen(names[i]->d_name) > 40) {
			free(names[i]);
			continue;
		}
		snprintf(path, sizeof(path), "/dev/input/%.40s", names[i]->d_name);
		free(names[i]);
		if (S.up && !strcmp(path, S.up_path)) {
			r = S.up_palm ? 3 : is_external(S.up) ? 1 : 2;
			if (r > best) {
				best = r;
				snprintf(path_out, n, "%s", path);
			}
			continue;
		}
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (libevdev_new_from_fd(fd, &dev) == 0) {
			r = rank(dev);
			if (list && r)
				printf("%s  %s%s\n", path, libevdev_get_name(dev), r == 3 ? "  (preferred)" : "");
			if (r > best) {
				best = r;
				snprintf(path_out, n, "%s", path);
			}
			libevdev_free(dev);
		}
		close(fd);
	}
	if (count > 0)
		free(names);
	return best;
}

static void close_upstream(const char *why)
{
	if (!S.up)
		return;
	if (S.vs == V_COAST || S.vs == V_SETTLE)
		lift_virtual();
	set_ticking(false);
	S.vs = V_PASS;
	mo_cancel(&S.mo);
	if (S.li_dev) {
		libinput_path_remove_device(S.li_dev);
		libinput_device_unref(S.li_dev);
		S.li_dev = NULL;
		handle_libinput();
	}
	if (S.ui)
		libevdev_uinput_destroy(S.ui);
	S.ui = NULL;
	libevdev_grab(S.up, LIBEVDEV_UNGRAB);
	libevdev_free(S.up);
	close(S.up_fd);
	if (S.up_palm)
		S.palm_seen_at = now_ms();
	printf("let go of %s (%s)\n", S.up_name, why);
	S.up = NULL;
	S.up_fd = -1;
	S.scroll_active = false;
}

/* The virtual touchpad: the touchpad as it is, with room_mm more surface on every side. The
 * name keeps the original as a prefix, so libinput's quirks for it still apply. */
static int create_clone(void)
{
	struct libevdev *proto = libevdev_new();
	const struct input_absinfo *ax = libevdev_get_abs_info(S.up, ABS_MT_POSITION_X);
	const struct input_absinfo *ay = libevdev_get_abs_info(S.up, ABS_MT_POSITION_Y);
	int rc, room_x, room_y;

	S.res_x = ax->resolution > 0 ? ax->resolution : (ax->maximum - ax->minimum) / 100.0;
	S.res_y = ay->resolution > 0 ? ay->resolution : (ay->maximum - ay->minimum) / 100.0;
	if (S.res_x <= 0)
		S.res_x = 1;
	if (S.res_y <= 0)
		S.res_y = 1;
	room_x = (int)fmin(S.cfg.room_mm * S.res_x, INT_MAX / 4);
	room_y = (int)fmin(S.cfg.room_mm * S.res_y, INT_MAX / 4);
	S.min_x = ax->minimum - room_x;
	S.max_x = ax->maximum + room_x;
	S.min_y = ay->minimum - room_y;
	S.max_y = ay->maximum + room_y;

	snprintf(S.ui_name, sizeof(S.ui_name), "%s%s", S.up_name, CLONE_SUFFIX);
	libevdev_set_name(proto, S.ui_name);
	libevdev_set_id_bustype(proto, libevdev_get_id_bustype(S.up));
	libevdev_set_id_vendor(proto, libevdev_get_id_vendor(S.up));
	libevdev_set_id_product(proto, libevdev_get_id_product(S.up));
	libevdev_set_id_version(proto, libevdev_get_id_version(S.up));
	for (unsigned p = 0; p <= INPUT_PROP_MAX; p++)
		if (libevdev_has_property(S.up, p))
			libevdev_enable_property(proto, p);
	for (unsigned type = EV_KEY; type < EV_MAX; type++) {
		int max;

		if (type == EV_REP || !libevdev_has_event_type(S.up, type))
			continue;
		max = libevdev_event_type_get_max(type);
		for (int code = 0; code <= max; code++) {
			struct input_absinfo a;

			if (!libevdev_has_event_code(S.up, type, code))
				continue;
			if (type != EV_ABS) {
				libevdev_enable_event_code(proto, type, code, NULL);
				continue;
			}
			a = *libevdev_get_abs_info(S.up, code);
			if (code == ABS_MT_POSITION_X || code == ABS_X) {
				a.minimum = S.min_x;
				a.maximum = S.max_x;
				a.resolution = (int)lround(S.res_x);
			} else if (code == ABS_MT_POSITION_Y || code == ABS_Y) {
				a.minimum = S.min_y;
				a.maximum = S.max_y;
				a.resolution = (int)lround(S.res_y);
			}
			libevdev_enable_event_code(proto, type, code, &a);
		}
	}
	rc = libevdev_uinput_create_from_device(proto, LIBEVDEV_UINPUT_OPEN_MANAGED, &S.ui);
	libevdev_free(proto);
	if (rc < 0) {
		fprintf(stderr, "cannot create the virtual touchpad: %s\n", strerror(-rc));
		S.ui = NULL;
		return -1;
	}
	/* A new device shows nothing: no contacts, nothing pressed. */
	memset(S.o_mt, 0, sizeof(S.o_mt));
	for (int s = 0; s < MAX_SLOTS; s++)
		S.o_mt[s][ABS_MT_TRACKING_ID - ABS_MT_SLOT] = -1;
	memset(S.o_abs, 0, sizeof(S.o_abs));
	memset(S.o_key, 0, sizeof(S.o_key));
	S.o_slot = 0;
	S.o_msc = 0;
	S.o_msc_at = now_ms();
	S.li_retry_at = now_ms() + 150; /* give udev a moment to set it up */
	printf("virtual touchpad: %s (%s), %.0f x %.0f mm with the room around it\n", S.ui_name,
	       libevdev_uinput_get_devnode(S.ui), (S.max_x - S.min_x) / S.res_x, (S.max_y - S.min_y) / S.res_y);
	return 0;
}

static bool open_upstream(const char *path)
{
	struct libevdev *dev = NULL;
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		return false;
	if (libevdev_new_from_fd(fd, &dev) < 0 || !rank(dev)) {
		libevdev_free(dev);
		close(fd);
		return false;
	}
	if (libevdev_get_num_slots(dev) <= 0 || libevdev_get_num_slots(dev) > MAX_SLOTS) {
		fprintf(stderr, "%s: unsupported slot count %d\n", path, libevdev_get_num_slots(dev));
		libevdev_free(dev);
		close(fd);
		return false;
	}
	if (libevdev_grab(dev, LIBEVDEV_GRAB) < 0) {
		/* Someone else has it, like palm rejection does with the real one. */
		libevdev_free(dev);
		close(fd);
		return false;
	}
	libevdev_set_clock_id(dev, CLOCK_MONOTONIC);
	S.up = dev;
	S.up_fd = fd;
	snprintf(S.up_path, sizeof(S.up_path), "%s", path);
	snprintf(S.up_name, sizeof(S.up_name), "%s", libevdev_get_name(dev));
	S.up_palm = has_suffix(S.up_name, PALM_SUFFIX);
	S.nslots = libevdev_get_num_slots(dev);
	S.has_msc = libevdev_has_event_code(dev, EV_MSC, MSC_TIMESTAMP);
	S.size_code = libevdev_has_event_code(dev, EV_ABS, ABS_MT_TOUCH_MAJOR) ? ABS_MT_TOUCH_MAJOR
		      : libevdev_has_event_code(dev, EV_ABS, ABS_MT_PRESSURE) ? ABS_MT_PRESSURE
									     : 0;
	for (int s = 0; s < MAX_SLOTS; s++)
		S.size_tid[s] = -1;
	S.nfb = 0;
	S.vs = V_PASS;
	S.scroll_active = false;
	if (create_clone() < 0) {
		libevdev_grab(dev, LIBEVDEV_UNGRAB);
		libevdev_free(dev);
		close(fd);
		S.up = NULL;
		S.up_fd = -1;
		return false;
	}
	printf("touchpad: %s (%s)\n", S.up_name, path);
	resync(); /* fingers already down when we start */
	return true;
}

/* Sit on the best touchpad there is. Moves up to palm rejection's when it appears, but only
 * while nothing is touching. */
static void scan(void)
{
	char path[64] = "";
	int best = best_touchpad(path, sizeof(path), false);
	int have = S.up ? (S.up_palm ? 3 : is_external(S.up) ? 1 : 2) : 0;

	if (best == 3)
		S.palm_seen_at = now_ms();
	if (!best || best <= have)
		return;
	if (best < 3 && now_ms() - S.palm_seen_at < PALM_WAIT_MS)
		return; /* palm rejection may be on its way back; leave it the real touchpad */
	if (S.up) {
		if (S.vs != V_PASS || out_contacts() || real_contacts())
			return;
		close_upstream("a better one appeared");
	}
	open_upstream(path);
}

/* ---- Reading the touchpad ----------------------------------------------------------- */

/* A real contact that isn't one of the two being held back. */
static bool new_contact(void)
{
	for (int s = 0; s < S.nslots; s++) {
		int tid = libevdev_get_slot_value(S.up, s, ABS_MT_TRACKING_ID);

		if (tid >= 0 && tid != S.held_tid[0] && tid != S.held_tid[1])
			return true;
	}
	return false;
}

static void process_frame(void)
{
	int real = real_contacts();
	bool lifting = track_lifting();

	switch (S.vs) {
	case V_PASS:
		if (S.cfg.enabled && S.li_dev && out_contacts() == 2 && (real < 2 || lifting) && !S.o_key[BTN_LEFT] &&
		    /* libinput's view of everything before this frame: was it scrolling? */
		    (handle_libinput(), S.scroll_active)) {
			/* The end of a two-finger scroll: hold the lift back. */
			S.vs = V_HOLD;
			S.hold_since = now_ms();
			S.held_tid[0] = S.held_tid[1] = -1;
			for (int sl = 0, k = 0; sl < S.nslots && k < 2; sl++)
				if (mt(sl, ABS_MT_TRACKING_ID) >= 0)
					S.held_tid[k++] = mt(sl, ABS_MT_TRACKING_ID); /* the real ids, as last copied */
			if (real == 0)
				decide();
			break;
		}
		forward_frame();
		break;
	case V_HOLD:
		if (real == 0) {
			decide();
		} else if (new_contact()) {
			/* A finger landed for the next scroll while the last one was still lifting:
			 * that scroll is over, and this one starts now. */
			S.vs = V_PASS;
			mo_cancel(&S.mo);
			handover();
		} else if (real >= 2 && !lifting) {
			/* The fingers pressed on again: just scrolling on. */
			S.vs = V_PASS;
			resync();
		}
		break;
	case V_COAST:
		if (real > 0) {
			/* Like a hand on a spinning wheel: it stops now, and the fingers take over at
			 * once, so a quick second scroll isn't lost. No settle: libinput reports the
			 * touch to apps, and those that coast by themselves stop on it. */
			begin_settle(SETTLE_CANCEL, "stopped by a touch");
			finish_settle();
		}
		break;
	case V_SETTLE:
		if (real > 0) {
			if (S.why == SETTLE_WRAP) {
				S.why = SETTLE_CANCEL;
				mo_stop(&S.mo);
			}
			finish_settle();
		}
		break;
	}
	S.nfb = 0;
}

static void handle_up_event(const struct input_event *e)
{
	if (e->type == EV_SYN && e->code == SYN_REPORT) {
		process_frame();
		return;
	}
	if (S.nfb < FB_MAX)
		S.fb[S.nfb++] = *e;
}

/* Returns -1 when the touchpad went away. */
static int read_upstream(void)
{
	struct input_event e;
	int rc;

	for (;;) {
		rc = libevdev_next_event(S.up, LIBEVDEV_READ_FLAG_NORMAL, &e);
		if (rc == LIBEVDEV_READ_STATUS_SYNC) {
			/* Events were dropped: libevdev catches its state up, and we copy that over. */
			while (rc == LIBEVDEV_READ_STATUS_SYNC)
				rc = libevdev_next_event(S.up, LIBEVDEV_READ_FLAG_SYNC, &e);
			S.nfb = 0;
			if (S.vs == V_PASS || S.vs == V_HOLD) {
				S.vs = V_PASS;
				resync();
			}
			continue;
		}
		if (rc == LIBEVDEV_READ_STATUS_SUCCESS) {
			handle_up_event(&e);
			continue;
		}
		if (rc == -EAGAIN)
			return 0;
		return -1;
	}
}

/* ---- Simulation: see a flick's whole path without a touchpad or root --------------- */

static int simulate(double speed)
{
	struct momentum m;
	double t = 0, dx, dy, total_units = 0, total_px = 0, elapsed = 0;
	double per_step = speed * 0.008;

	mo_init(&m);
	for (int i = 0; i < 12; i++, t += 8)
		mo_feed(&m, t, 0, per_step); /* fingers moving at `speed` for ~100 ms */
	if (!mo_lift(&m, t, &S.cfg)) {
		printf("A flick of %.0f px/s does not coast with these settings (min_velocity %.0f, enabled %s).\n",
		       speed, S.cfg.min_velocity, S.cfg.enabled ? "yes" : "no");
		return 0;
	}
	printf("Fingers lift at %.0f px/s. Coasting, with your settings:\n\n   time   px/s   moved\n", hypot(m.vx, m.vy));
	while (mo_step(&m, 0.008, &S.cfg, &dx, &dy)) {
		elapsed += 8;
		total_units += dy;
		if ((int)elapsed % 100 == 0)
			printf("  %4.0f ms %6.0f  %5.0f px\n", elapsed, hypot(m.vx, m.vy), fabs(total_units * S.cfg.gain));
	}
	total_px = fabs(total_units * S.cfg.gain);
	printf("\nIt coasts for about %.0f ms and moves the page about %.0f px.\n", elapsed, total_px);
	return 0;
}

/* ---- Main ------------------------------------------------------------------------ */

/* Returns true when the daemon must restart to apply the change (the room's size). */
static bool load_config(bool report)
{
	struct inertial_config next;
	int rc = inertial_config_load(S.conf_path, &next, stderr);
	bool restart;

	if (rc < 0) {
		fprintf(stderr, "cannot read %s: keeping the settings in use\n", S.conf_path);
		return false;
	}
	if (rc > 0)
		fprintf(stderr, "%d problem(s) in %s; those lines use their defaults\n", rc, S.conf_path);
	restart = next.room_mm != S.cfg.room_mm;
	S.cfg = next;
	if (!S.cfg.enabled && S.vs == V_COAST)
		begin_settle(SETTLE_CANCEL, "turned off");
	write_stats(true);
	if (report)
		printf("settings reloaded (%s, glide %.0f-%.0f ms, gain %.2f)\n", S.cfg.enabled ? "on" : "off",
		       S.cfg.glide_min_ms, S.cfg.glide_max_ms, S.cfg.gain);
	if (restart)
		printf("room_mm changed; restarting to make the virtual touchpad again\n");
	return restart;
}

static void usage(void)
{
	fprintf(stderr, "Usage: omarchy-dtp-inertiad [--config FILE]\n"
			"       omarchy-dtp-inertiad --check-config FILE\n"
			"       omarchy-dtp-inertiad --list\n"
			"       omarchy-dtp-inertiad --simulate [PIXELS_PER_SECOND]\n"
			"       omarchy-dtp-inertiad --sample-stats\n");
}

int main(int argc, char **argv)
{
	static const struct option opts[] = {
		{ "config", required_argument, NULL, 'c' },
		{ "check-config", required_argument, NULL, 'k' },
		{ "list", no_argument, NULL, 'l' },
		{ "simulate", optional_argument, NULL, 's' },
		{ "stats", required_argument, NULL, 'f' },
		{ "sample-stats", no_argument, NULL, 'p' },
		{ "help", no_argument, NULL, 'h' },
		{ 0 },
	};
	bool list = false, sim = false;
	double sim_speed = 1200;
	sigset_t mask;
	int sfd, ifd = -1, opt;
	char conf_dir[256], conf_name[128];
	double last_scan = 0, scan_at = 0;
	int dev_wd = -1;

	S.conf_path = CONF_DEFAULT;
	S.stats_path = getenv("OMARCHY_DTP_INERTIAL_STATS") ? getenv("OMARCHY_DTP_INERTIAL_STATS") : STATS_DEFAULT_PATH;
	inertial_config_defaults(&S.cfg);
	while ((opt = getopt_long(argc, argv, "", opts, NULL)) != -1) {
		switch (opt) {
		case 'c':
			S.conf_path = optarg;
			break;
		case 'k': {
			struct inertial_config c;
			int rc = inertial_config_load(optarg, &c, stderr);

			return rc == 0 ? 0 : 1;
		}
		case 'l':
			list = true;
			break;
		case 'f':
			S.stats_path = optarg;
			break;
		case 'p': {
			struct inertial_stats st;
			char buf[2048];

			stats_sample(&st);
			if (stats_json(buf, sizeof(buf), &st) < 0)
				return 1;
			puts(buf);
			return 0;
		}
		case 's':
			sim = true;
			if (optarg)
				sim_speed = atof(optarg);
			break;
		default:
			usage();
			return opt == 'h' ? 0 : 2;
		}
	}
	if (sim) {
		/* `--simulate 3000` as well as `--simulate=3000`: getopt only takes the second. */
		if (optind < argc && atof(argv[optind]) > 0)
			sim_speed = atof(argv[optind]);
		inertial_config_load(S.conf_path, &S.cfg, stderr);
		return simulate(sim_speed);
	}
	if (list) {
		char path[64];

		return best_touchpad(path, sizeof(path), true) ? 0 : 1;
	}

	mo_init(&S.mo);
	inertial_config_load(S.conf_path, &S.cfg, stderr);
	setvbuf(stdout, NULL, _IOLBF, 0);
	/* A first guess until the first scroll measures it: libinput's touchpad units are about
	 * 1/1000 inch, which the compositor's scroll factor turns into pixels. */
	S.mm_per_px = 25.4 / 1000.0 / fmax(S.cfg.touchpad_scroll_factor, 1e-6);
	/* At boot palm rejection starts just before us; give its touchpad a moment to appear. */
	S.palm_seen_at = now_ms() - PALM_WAIT_MS + 2000.0;

	S.li = libinput_path_create_context(&iface, NULL);
	if (!S.li)
		return 1;
	S.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);

	sigemptyset(&mask);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGHUP);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);

	/* Reload the settings the moment the file is saved. */
	{
		char tmp[256];

		snprintf(tmp, sizeof(tmp), "%s", S.conf_path);
		snprintf(conf_dir, sizeof(conf_dir), "%s", dirname(tmp));
		snprintf(tmp, sizeof(tmp), "%s", S.conf_path);
		snprintf(conf_name, sizeof(conf_name), "%s", basename(tmp));
		ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
		if (ifd >= 0)
			inotify_add_watch(ifd, conf_dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
		if (ifd >= 0)
			dev_wd = inotify_add_watch(ifd, "/dev/input", IN_CREATE | IN_ATTRIB);
	}

	printf("omarchy-dtp-inertiad started (%s)\n", S.cfg.enabled ? "on" : "off");
	scan();
	last_scan = now_ms();

	for (;;) {
		struct pollfd pfd[5];
		int n = 0, li_idx, t_idx, s_idx, i_idx, u_idx = -1;
		double until = 60000.0;
		int timeout;

		if (scan_at > 0)
			until = fmin(until, scan_at - now_ms());

		if (S.vs == V_HOLD)
			until = fmin(until, S.hold_since + S.cfg.lift_hold_ms - now_ms());
		if (S.ui && !S.li_dev)
			until = fmin(until, S.li_retry_at - now_ms());
		if (S.cfg.overlay)
			until = fmin(until, 100);
		if (!S.up)
			until = fmin(until, SCAN_IDLE_MS - (now_ms() - last_scan));
		timeout = until < 0 ? 0 : (int)until + 1;

		li_idx = n;
		pfd[n++] = (struct pollfd){ libinput_get_fd(S.li), POLLIN, 0 };
		t_idx = n;
		pfd[n++] = (struct pollfd){ S.tfd, POLLIN, 0 };
		s_idx = n;
		pfd[n++] = (struct pollfd){ sfd, POLLIN, 0 };
		i_idx = n;
		pfd[n++] = (struct pollfd){ ifd, POLLIN, 0 };
		if (S.up) {
			u_idx = n;
			pfd[n++] = (struct pollfd){ S.up_fd, POLLIN, 0 };
		}

		if (poll(pfd, n, timeout) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pfd[s_idx].revents & POLLIN) {
			struct signalfd_siginfo si;

			while (read(sfd, &si, sizeof(si)) == sizeof(si)) {
				if (si.ssi_signo != SIGHUP || load_config(true))
					goto out;
			}
		}
		if (pfd[i_idx].revents & POLLIN) {
			char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
			ssize_t len = read(ifd, buf, sizeof(buf));

			for (char *p = buf; len > 0 && p < buf + len;) {
				struct inotify_event *ie = (struct inotify_event *)p;

				if (ie->wd == dev_wd) {
					/* A new input device; palm rejection's touchpad, perhaps. */
					if (ie->len && !strncmp(ie->name, "event", 5) && (!S.up || !S.up_palm) && scan_at == 0)
						scan_at = now_ms() + SCAN_DELAY_MS;
				} else if (ie->len && !strcmp(ie->name, conf_name) && load_config(true)) {
					goto out;
				}
				p += sizeof(*ie) + ie->len;
			}
		}
		if (u_idx >= 0 && (pfd[u_idx].revents & (POLLIN | POLLERR | POLLHUP))) {
			if (read_upstream() < 0)
				close_upstream("it went away");
		}
		if (pfd[li_idx].revents & POLLIN)
			handle_libinput();
		if (pfd[t_idx].revents & POLLIN)
			tick();
		if (S.vs == V_HOLD && now_ms() - S.hold_since >= S.cfg.lift_hold_ms) {
			/* A finger stayed down: the scroll is over without a flick, and that finger starts
			 * a touch of its own from here, so it doesn't fling the pointer. */
			S.vs = V_PASS;
			mo_cancel(&S.mo);
			if (S.cfg.debug)
				printf("lift: a finger stayed down for %.0f ms; it starts a new touch\n", S.cfg.lift_hold_ms);
			handover();
		}
		attach_libinput();
		if ((scan_at > 0 && now_ms() >= scan_at) || (!S.up && now_ms() - last_scan >= SCAN_IDLE_MS)) {
			scan();
			last_scan = now_ms();
			/* Still on the real touchpad while palm rejection's is there: it was busy, try again. */
			scan_at = S.up && !S.up_palm && S.palm_seen_at > last_scan - 1 ? now_ms() + 1000.0 : 0;
		}
		write_stats(false);
	}
out:
	if (S.stats_written)
		unlink(S.stats_path);
	close_upstream("stopping");
	libinput_unref(S.li);
	return 0;
}
