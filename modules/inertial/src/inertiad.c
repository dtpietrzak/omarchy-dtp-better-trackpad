/* omarchy-dtp-inertiad: momentum for two-finger touchpad scrolling, for the
 * whole desktop at once.
 *
 * Wayland compositors, and most toolkits on them, stop scrolling the instant
 * your fingers lift. This daemon watches the touchpad the way the compositor
 * does (through libinput, so the scroll values are the same ones), notices when
 * two-finger scrolling ends and how fast it was going, and keeps scrolling for
 * a moment by sending mouse-wheel events through a virtual mouse. Every app
 * scrolls from those like from any wheel, so there is one place to tune it.
 *
 * It never touches the real touchpad: no grab, no changes. If it stops, the
 * touchpad is exactly as it was. */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>
#include <libgen.h>
#include <libinput.h>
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
#define TICK_NS 8000000L /* 125 steps a second */
#define MAX_WATCH 8
#define SCAN_EVERY_MS 3000.0
#define STATS_DEFAULT_PATH "/run/omarchy-dtp-inertial/stats.json"
#define STATS_EVERY_MS 33.0
#define EV_RING 256
#define VIRTUAL_NAME "omarchy-dtp-inertial virtual mouse"

struct watch {
	int fd;
	struct libevdev *dev;
	char path[64];
};

static struct {
	const char *conf_path;
	struct inertial_config cfg;
	struct momentum mo;
	struct libinput *li;
	struct libevdev_uinput *ui;
	struct watch watches[MAX_WATCH];
	int nwatch;
	int tfd;
	bool ticking;
	double last_tick;
	double rem_x, rem_y;
	/* for the log */
	double total_x, total_y;
	double flick_speed;
	/* for the on-screen debugger */
	const char *stats_path;
	bool stats_written;
	double last_stats_write;
	struct inertial_stats stats; /* the running totals and history; the rest is filled in per write */
	double last_scroll_ms;       /* daemon clock, when the fingers last scrolled */
	double last_step_t;          /* libinput clock, time of the last scroll step */
	double step_raw, step_px, peak;
	/* the scroll in progress */
	bool g_active;
	double g_start_t, g_path_px;
	int g_steps;
	double ev_times[EV_RING];
	int ev_head;
	double coast_started;
	long wheel_units;
} S = { .tfd = -1 };

static double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* ---- Devices ----------------------------------------------------------------- */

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

/* A touchpad: multi-touch positions, finger tools, and the "pointer" property
 * that separates it from a touchscreen. Not our own virtual mouse. */
static bool is_touchpad(struct libevdev *dev)
{
	return libevdev_has_event_code(dev, EV_ABS, ABS_MT_POSITION_X) &&
	       libevdev_has_event_code(dev, EV_KEY, BTN_TOOL_FINGER) &&
	       libevdev_has_property(dev, INPUT_PROP_POINTER) && !libevdev_has_property(dev, INPUT_PROP_DIRECT) &&
	       strcmp(libevdev_get_name(dev), VIRTUAL_NAME) != 0;
}

static bool watching(const char *path)
{
	for (int i = 0; i < S.nwatch; i++)
		if (!strcmp(S.watches[i].path, path))
			return true;
	return false;
}

static void drop_watch(int i)
{
	libevdev_free(S.watches[i].dev);
	close(S.watches[i].fd);
	S.watches[i] = S.watches[--S.nwatch];
}

/* Find touchpads we are not following yet and follow them. This catches the
 * palm-rejection virtual trackpad appearing after we started, too. The real
 * one may be grabbed by it, which is fine: we follow whichever one the
 * compositor does, and a grabbed one simply says nothing. */
static int scan_devices(bool list_only)
{
	DIR *d = opendir("/dev/input");
	struct dirent *e;
	int found = 0;

	if (!d)
		return 0;
	while ((e = readdir(d))) {
		char path[64];
		struct libevdev *dev = NULL;

		if (strlen(e->d_name) > 40)
			continue;
		int fd;

		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%.40s", e->d_name);
		if (!list_only && watching(path))
			continue;
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (libevdev_new_from_fd(fd, &dev) < 0 || !is_touchpad(dev)) {
			libevdev_free(dev);
			close(fd);
			continue;
		}
		found++;
		if (list_only) {
			printf("%s  %s\n", path, libevdev_get_name(dev));
			libevdev_free(dev);
			close(fd);
			continue;
		}
		if (S.nwatch >= MAX_WATCH || !libinput_path_add_device(S.li, path)) {
			libevdev_free(dev);
			close(fd);
			continue;
		}
		snprintf(S.watches[S.nwatch].path, sizeof(S.watches[0].path), "%s", path);
		S.watches[S.nwatch].fd = fd;
		S.watches[S.nwatch].dev = dev;
		S.nwatch++;
		printf("following %s (%s)\n", path, libevdev_get_name(dev));
	}
	closedir(d);
	return found;
}

static int create_virtual_mouse(void)
{
	struct libevdev *dev = libevdev_new();
	int rc;

	libevdev_set_name(dev, VIRTUAL_NAME);
	libevdev_set_id_bustype(dev, BUS_VIRTUAL);
	libevdev_set_id_vendor(dev, 0x1);
	libevdev_set_id_product(dev, 0x1);
	libevdev_enable_event_type(dev, EV_REL);
	/* A mouse libinput will accept: motion axes and a button, plus the wheels. */
	{
		static const int rel[] = { REL_X, REL_Y, REL_WHEEL, REL_HWHEEL, REL_WHEEL_HI_RES, REL_HWHEEL_HI_RES };

		for (size_t i = 0; i < sizeof(rel) / sizeof(rel[0]); i++)
			libevdev_enable_event_code(dev, EV_REL, rel[i], NULL);
	}
	libevdev_enable_event_type(dev, EV_KEY);
	libevdev_enable_event_code(dev, EV_KEY, BTN_LEFT, NULL);
	libevdev_enable_event_code(dev, EV_KEY, BTN_RIGHT, NULL);
	rc = libevdev_uinput_create_from_device(dev, LIBEVDEV_UINPUT_OPEN_MANAGED, &S.ui);
	libevdev_free(dev);
	if (rc < 0) {
		fprintf(stderr, "cannot create the virtual mouse: %s\n", strerror(-rc));
		return -1;
	}
	return 0;
}

/* ---- Momentum ---------------------------------------------------------------- */

/* ---- The on-screen debugger's numbers -------------------------------------------------- */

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
	/* Raw scroll values are the plain ones (fingers moving down is positive), so the fingers went
	 * up when vy is negative. With natural scrolling the page follows the fingers, which is wheel
	 * up when the fingers went down; `reverse` flips the coast. */
	{
		double vy = coasted ? S.mo.vy : 0;
		int fingers = vy > 0 ? -1 : vy < 0 ? 1 : 0;
		int wheel = fingers == 0 ? 0 : (S.cfg.touchpad_natural ? -fingers : fingers);

		if (S.cfg.mouse_natural)
			wheel = -wheel;
		st->last.finger_dir = fingers;
		st->last.wheel_dir = S.cfg.reverse ? -wheel : wheel;
	}
	st->last.gap_ms = S.last_step_t > 0 ? lift_t - S.last_step_t : 0;
	/* The whole gesture, kept on screen until the next one starts: a light flick is over too
	 * quickly to read while it happens. */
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
	st.finger_speed = !S.ticking && t - S.last_scroll_ms < 200.0 ? mo_current_speed(&S.mo, &S.cfg) : 0;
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
		st.coast.wheel_units = S.wheel_units;
	}
	snprintf(st.device, sizeof(st.device), "%s", S.nwatch ? libevdev_get_name(S.watches[0].dev) : "no touchpad found");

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

static void stop_ticking(void)
{
	struct itimerspec off = { 0 };

	if (S.ticking && S.cfg.debug)
		printf("coast ended: moved %.0f px down, %.0f px across\n", S.total_x, S.total_y);
	if (S.ticking)
		S.stats.last.distance_px = hypot(S.total_x, S.total_y);
	S.ticking = false;
	S.rem_x = S.rem_y = 0;
	timerfd_settime(S.tfd, 0, &off, NULL);
}

/* Stop a coast that is running. The scroll steps recorded so far are kept: lifting two
 * fingers can touch the pad once more just before the lift is reported, and wiping the
 * speed then is what made flicks start only some of the time. */
static void cancel(const char *why)
{
	if (S.ticking && S.cfg.debug)
		printf("coast cancelled: %s\n", why);
	mo_stop(&S.mo);
	if (S.ticking)
		stop_ticking();
}

static void emit_wheel(int hx, int hy)
{
	if (!hx && !hy)
		return;
	if (hy)
		libevdev_uinput_write_event(S.ui, EV_REL, REL_WHEEL_HI_RES, hy);
	if (hx)
		libevdev_uinput_write_event(S.ui, EV_REL, REL_HWHEEL_HI_RES, hx);
	libevdev_uinput_write_event(S.ui, EV_SYN, SYN_REPORT, 0);
}

static void tick(void)
{
	uint64_t expirations;
	double t = now_ms(), dx, dy;
	int hx, hy;
	bool more;

	if (read(S.tfd, &expirations, sizeof(expirations)) < 0)
		return;
	more = mo_step(&S.mo, (t - S.last_tick) / 1000.0, &S.cfg, &dx, &dy);
	S.last_tick = t;
	S.total_x += dx;
	S.total_y += dy;
	mo_to_wheel(&S.cfg, dx, dy, &S.rem_x, &S.rem_y, &hx, &hy);
	emit_wheel(hx, hy);
	S.wheel_units += abs(hx) + abs(hy);
	if (!more)
		stop_ticking();
	write_stats(false);
}

static void start_coast(void)
{
	struct itimerspec spec = { .it_interval = { 0, TICK_NS }, .it_value = { 0, TICK_NS } };

	S.ticking = true;
	S.rem_x = S.rem_y = 0;
	S.total_x = S.total_y = 0;
	S.wheel_units = 0;
	S.coast_started = now_ms();
	S.last_tick = now_ms();
	timerfd_settime(S.tfd, 0, &spec, NULL);
}

/* ---- libinput events ----------------------------------------------------------- */

static void handle_libinput(void)
{
	struct libinput_event *ev;

	libinput_dispatch(S.li);
	while ((ev = libinput_get_event(S.li))) {
		enum libinput_event_type type = libinput_event_get_type(ev);

		switch (type) {
		case LIBINPUT_EVENT_POINTER_SCROLL_FINGER: {
			struct libinput_event_pointer *p = libinput_event_get_pointer_event(ev);
			double t = libinput_event_pointer_get_time_usec(p) / 1000.0, dx = 0, dy = 0;
			bool has_v = libinput_event_pointer_has_axis(p, LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL);
			bool has_h = libinput_event_pointer_has_axis(p, LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL);

			if (has_v)
				dy = libinput_event_pointer_get_scroll_value(p, LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL);
			if (has_h)
				dx = libinput_event_pointer_get_scroll_value(p, LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL);
			if (dx == 0 && dy == 0) {
				/* Zero on every axis it reports: the fingers lifted. */
				if (S.ticking)
					stop_ticking();
				if (mo_lift(&S.mo, t, &S.cfg)) {
					S.flick_speed = hypot(S.mo.vx, S.mo.vy);
					note_lift(S.mo.last_speed, true, t);
					if (S.cfg.debug)
						printf("flick: %.0f px/s (v %.0f, h %.0f), time constant %.0f ms, about %.0f ms in all\n", S.flick_speed,
						       S.mo.vy, S.mo.vx, S.mo.tau * 1000.0,
						       S.mo.tau * 1000.0 * log(fmax(S.flick_speed, 1.0) / fmax(S.cfg.stop_velocity, 1e-6)));
					start_coast();
				} else {
					note_lift(S.mo.last_speed, false, t);
					if (S.cfg.debug)
						printf("lift: %.0f px/s, no coast (%s)\n", S.mo.last_speed, mo_reason_text(S.mo.reason));
				}
			} else {
				if (S.ticking)
					cancel("scrolling again");
				/* Into pixels, the way the compositor scales this touchpad. */
				mo_feed(&S.mo, t, dx * S.cfg.touchpad_scroll_factor, dy * S.cfg.touchpad_scroll_factor);
				note_scroll_event();
				S.last_step_t = t;
				S.step_raw = hypot(dx, dy);
				S.step_px = S.step_raw * S.cfg.touchpad_scroll_factor;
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
			}
			break;
		}
		case LIBINPUT_EVENT_DEVICE_ADDED: {
			/* The values must be the plain ones whatever libinput defaults to for this pad:
			 * the compositor applies natural scrolling itself, and the coast works out the
			 * direction from that setting. */
			struct libinput_device *dev = libinput_event_get_device(ev);

			if (libinput_device_config_scroll_has_natural_scroll(dev)) {
				int was = libinput_device_config_scroll_get_natural_scroll_enabled(dev);

				libinput_device_config_scroll_set_natural_scroll_enabled(dev, 0);
				printf("%s: natural scrolling was %s in libinput, now off here\n", libinput_device_get_name(dev),
				       was ? "on" : "off");
			}
			break;
		}
		case LIBINPUT_EVENT_POINTER_MOTION:
		case LIBINPUT_EVENT_POINTER_MOTION_ABSOLUTE:
		case LIBINPUT_EVENT_POINTER_BUTTON:
		case LIBINPUT_EVENT_POINTER_SCROLL_WHEEL:
		case LIBINPUT_EVENT_POINTER_SCROLL_CONTINUOUS:
		case LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN:
		case LIBINPUT_EVENT_GESTURE_PINCH_BEGIN:
			cancel("other input");
			break;
		default:
			break;
		}
		libinput_event_destroy(ev);
	}
	write_stats(false);
}

/* A finger landing stops the coast even before it moves: like putting a hand
 * on a spinning wheel. Reads the touchpad's own events for that. */
static void handle_touch(int i)
{
	struct input_event ie;
	int rc;

	do {
		rc = libevdev_next_event(S.watches[i].dev, LIBEVDEV_READ_FLAG_NORMAL, &ie);
		if (rc == LIBEVDEV_READ_STATUS_SYNC) {
			while (libevdev_next_event(S.watches[i].dev, LIBEVDEV_READ_FLAG_SYNC, &ie) == LIBEVDEV_READ_STATUS_SYNC)
				;
			continue;
		}
		if (rc == LIBEVDEV_READ_STATUS_SUCCESS && ie.type == EV_KEY && ie.value == 1 &&
		    (ie.code == BTN_TOUCH || ie.code == BTN_TOOL_FINGER || ie.code == BTN_TOOL_DOUBLETAP ||
		     ie.code == BTN_TOOL_TRIPLETAP || ie.code == BTN_TOOL_QUADTAP))
			cancel("finger down");
	} while (rc == LIBEVDEV_READ_STATUS_SUCCESS || rc == LIBEVDEV_READ_STATUS_SYNC);
	if (rc != -EAGAIN) { /* the device went away */
		printf("lost %s\n", S.watches[i].path);
		drop_watch(i);
	}
}

/* ---- Simulation: see a flick's whole path without a touchpad or root --------------- */

static int simulate(double speed)
{
	struct momentum m;
	double t = 0, dx, dy, rx = 0, ry = 0, total_units = 0, total_px = 0, elapsed = 0;
	int hx, hy, notches120 = 0;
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
		mo_to_wheel(&S.cfg, dx, dy, &rx, &ry, &hx, &hy);
		notches120 += hy;
		if ((int)elapsed % 100 == 0)
			printf("  %4.0f ms %6.0f  %5.0f px\n", elapsed, hypot(m.vx, m.vy), fabs(total_units * S.cfg.gain));
	}
	total_px = fabs(total_units * S.cfg.gain);
	printf("\nIt coasts for about %.0f ms and moves the page about %.0f px (%.1f wheel notches).\n", elapsed, total_px,
	       abs(notches120) / 120.0);
	return 0;
}

/* ---- Main ------------------------------------------------------------------------ */

static void load_config(bool report)
{
	struct inertial_config next;
	int rc = inertial_config_load(S.conf_path, &next, stderr);

	if (rc < 0) {
		fprintf(stderr, "cannot read %s: keeping the settings in use\n", S.conf_path);
		return;
	}
	if (rc > 0)
		fprintf(stderr, "%d problem(s) in %s; those lines use their defaults\n", rc, S.conf_path);
	S.cfg = next;
	if (!S.cfg.enabled)
		cancel("turned off");
	write_stats(true);
	if (report)
		printf("settings reloaded (%s, glide %.0f-%.0f ms, gain %.2f)\n", S.cfg.enabled ? "on" : "off",
		       S.cfg.glide_min_ms, S.cfg.glide_max_ms, S.cfg.gain);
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
	double last_scan = 0;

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
	if (list)
		return scan_devices(true) ? 0 : 1;

	mo_init(&S.mo);
	inertial_config_load(S.conf_path, &S.cfg, stderr);
	setvbuf(stdout, NULL, _IOLBF, 0);

	S.li = libinput_path_create_context(&iface, NULL);
	if (!S.li || create_virtual_mouse() < 0)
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
	}

	printf("omarchy-dtp-inertiad started (%s)\n", S.cfg.enabled ? "on" : "off");
	scan_devices(false);
	last_scan = now_ms();

	for (;;) {
		struct pollfd pfd[4 + MAX_WATCH];
		int n = 0, li_idx, t_idx, s_idx, i_idx, w_idx;
		/* Look for a touchpad that appeared (or came back from suspend) every few seconds,
		 * and only then: opening every input device is slow, and doing it on each wake-up
		 * made libinput report "event processing lagging behind". */
		double until_scan = SCAN_EVERY_MS - (now_ms() - last_scan);
		int timeout = until_scan < 0 ? 0 : (int)until_scan + 1;

		/* The on-screen debugger wants to see things settle, so wake up for it. */
		if (S.cfg.overlay && timeout > 100)
			timeout = 100;

		li_idx = n;
		pfd[n++] = (struct pollfd){ libinput_get_fd(S.li), POLLIN, 0 };
		t_idx = n;
		pfd[n++] = (struct pollfd){ S.tfd, POLLIN, 0 };
		s_idx = n;
		pfd[n++] = (struct pollfd){ sfd, POLLIN, 0 };
		i_idx = n;
		pfd[n++] = (struct pollfd){ ifd, POLLIN, 0 };
		w_idx = n;
		for (int i = 0; i < S.nwatch; i++)
			pfd[n++] = (struct pollfd){ S.watches[i].fd, POLLIN, 0 };

		if (poll(pfd, n, timeout) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pfd[s_idx].revents & POLLIN) {
			struct signalfd_siginfo si;

			while (read(sfd, &si, sizeof(si)) == sizeof(si)) {
				if (si.ssi_signo == SIGHUP)
					load_config(true);
				else
					goto out;
			}
		}
		if (pfd[i_idx].revents & POLLIN) {
			char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
			ssize_t len = read(ifd, buf, sizeof(buf));

			for (char *p = buf; len > 0 && p < buf + len;) {
				struct inotify_event *ie = (struct inotify_event *)p;

				if (ie->len && !strcmp(ie->name, conf_name))
					load_config(true);
				p += sizeof(*ie) + ie->len;
			}
		}
		if (pfd[li_idx].revents & POLLIN)
			handle_libinput();
		if (pfd[t_idx].revents & POLLIN)
			tick();
		for (int i = S.nwatch - 1; i >= 0; i--)
			if (i + w_idx < n && (pfd[i + w_idx].revents & (POLLIN | POLLERR | POLLHUP)))
				handle_touch(i);
		if (now_ms() - last_scan >= SCAN_EVERY_MS) {
			scan_devices(false);
			last_scan = now_ms();
		}
		write_stats(false);
	}
out:
	if (S.stats_written)
		unlink(S.stats_path);
	cancel("stopping");
	libinput_unref(S.li);
	libevdev_uinput_destroy(S.ui);
	return 0;
}
