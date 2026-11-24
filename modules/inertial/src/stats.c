#include "stats.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* A finite number, or 0: JSON has no NaN or infinity. */
static double fin(double v)
{
	return isfinite(v) ? v : 0.0;
}

/* The string with quotes and backslashes escaped and control characters dropped. */
static void json_string(char *out, size_t size, const char *in)
{
	size_t n = 0;

	for (; *in && n + 2 < size; in++) {
		unsigned char c = (unsigned char)*in;

		if (c < 0x20)
			continue;
		if (c == '"' || c == '\\')
			out[n++] = '\\';
		out[n++] = (char)c;
	}
	out[n] = '\0';
}

int stats_json(char *buf, size_t size, const struct inertial_stats *s)
{
	char device[200];
	int n, i;

	json_string(device, sizeof(device), s->device);
	n = snprintf(buf, size,
		     "{\"at\":%lld,\"state\":\"%s\",\"fingerSpeed\":%.1f,\"scrollSpeed\":%.1f,\"eventsPerSecond\":%.0f,"
		     "\"stepRaw\":%.1f,\"stepPx\":%.2f,\"peakSpeed\":%.0f,"
		     "\"lifts\":%d,\"flicks\":%d,"
		     "\"last\":{\"any\":%s,\"speed\":%.0f,\"peak\":%.0f,\"gapMs\":%.0f,\"durationMs\":%.0f,\"steps\":%d,\"scrolledPx\":%.0f,\"avgSpeed\":%.0f,\"reason\":\"%s\",\"wheelDir\":%d,\"fingerDir\":%d,\"coasted\":%s,\"tauMs\":%.0f,\"totalMs\":%.0f,\"distancePx\":%.0f},"
		     "\"current\":{\"durationMs\":%.0f,\"steps\":%d,\"scrolledPx\":%.0f},\"coast\":{\"speed\":%.0f,\"elapsedMs\":%.0f,\"distancePx\":%.0f,\"fingerMm\":%ld},"
		     "\"settings\":{\"enabled\":%s,\"minVelocity\":%.1f,\"maxVelocity\":%.0f,\"glideMinMs\":%.0f,"
		     "\"glideMaxMs\":%.0f,\"gain\":%.2f,\"stopVelocity\":%.0f},"
		     "\"device\":\"%s\",\"history\":[",
		     s->at_ms, strcmp(s->state, "scrolling") == 0 || strcmp(s->state, "coasting") == 0 ? s->state : "idle",
		     fin(s->finger_speed), fin(s->scroll_speed), fin(s->events_per_s), fin(s->step_raw), fin(s->step_px), fin(s->peak_speed), s->lifts,
		     s->flicks, s->last.any ? "true" : "false", fin(s->last.speed), fin(s->last.peak), fin(s->last.gap_ms), fin(s->last.duration_ms), s->last.steps,
		     fin(s->last.scrolled_px), fin(s->last.avg_speed), s->last.reason ? s->last.reason : "",
		     s->last.wheel_dir, s->last.finger_dir, s->last.coasted ? "true" : "false", fin(s->last.tau_ms), fin(s->last.total_ms),
		     fin(s->last.distance_px), fin(s->current.duration_ms), s->current.steps, fin(s->current.scrolled_px), fin(s->coast.speed), fin(s->coast.elapsed_ms), fin(s->coast.distance_px),
		     s->coast.finger_mm, s->cfg.enabled ? "true" : "false", fin(s->cfg.min_velocity),
		     fin(s->cfg.max_velocity), fin(s->cfg.glide_min_ms), fin(s->cfg.glide_max_ms), fin(s->cfg.gain),
		     fin(s->cfg.stop_velocity), device);
	if (n < 0 || (size_t)n >= size)
		return -1;
	for (i = 0; i < s->nhistory && i < STATS_HISTORY; i++) {
		int m = snprintf(buf + n, size - n, "%s{\"speed\":%.0f,\"peak\":%.0f,\"durationMs\":%.0f,\"scrolledPx\":%.0f,\"coasted\":%s}", i ? "," : "",
				 fin(s->history[i].speed), fin(s->history[i].peak), fin(s->history[i].duration_ms),
				 fin(s->history[i].scrolled_px), s->history[i].coasted ? "true" : "false");

		if (m < 0 || (size_t)m >= size - n)
			return -1;
		n += m;
	}
	if ((size_t)n + 3 > size)
		return -1;
	memcpy(buf + n, "]}", 3);
	return n + 2;
}

void stats_sample(struct inertial_stats *s)
{
	struct timespec ts;

	memset(s, 0, sizeof(*s));
	inertial_config_defaults(&s->cfg);
	clock_gettime(CLOCK_REALTIME, &ts);
	s->at_ms = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
	s->state = "coasting";
	s->finger_speed = 0;
	s->events_per_s = 0;
	s->lifts = 12;
	s->flicks = 7;
	s->last.any = true;
	s->step_raw = 312;
	s->step_px = 7.8;
	s->peak_speed = 0;
	s->last.speed = 2410;
	s->last.peak = 2890;
	s->last.gap_ms = 14;
	s->last.duration_ms = 210;
	s->last.steps = 24;
	s->last.scrolled_px = 310;
	s->last.avg_speed = 1480;
	s->last.reason = "coasts";
	s->last.wheel_dir = 1;
	s->last.finger_dir = -1;
	s->last.coasted = true;
	s->last.tau_ms = 1980;
	s->last.total_ms = 8100;
	s->last.distance_px = 0;
	s->coast.speed = 1130;
	s->coast.elapsed_ms = 1450;
	s->coast.distance_px = 2980;
	s->coast.finger_mm = 212;
	s->history[0] = (typeof(s->history[0])){ 2410, 2890, 210, 310, true };
	s->history[1] = (typeof(s->history[0])){ 95, 130, 90, 9, false };
	s->history[2] = (typeof(s->history[0])){ 840, 1020, 160, 120, true };
	s->history[3] = (typeof(s->history[0])){ 1760, 2100, 250, 380, true };
	s->history[4] = (typeof(s->history[0])){ 60, 75, 70, 4, false };
	s->nhistory = 5;
	snprintf(s->device, sizeof(s->device), "Apple MTP multi-touch (palm rejection)");
}
