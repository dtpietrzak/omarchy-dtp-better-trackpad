#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum kind { K_BOOL, K_DOUBLE, K_REPLACED, K_CURVE, K_POLY };

struct key {
	const char *name;
	enum kind kind;
	size_t offset;
	double min, max;
};

#define F(field) offsetof(struct inertial_config, field)

static const struct key keys[] = {
	{ "enabled", K_BOOL, F(enabled), 0, 1 },
	{ "debug", K_BOOL, F(debug), 0, 1 },
	{ "overlay", K_BOOL, F(overlay), 0, 1 },
	{ "glide_min_ms", K_DOUBLE, F(glide_min_ms), 10, 60000 },
	{ "glide_max_ms", K_DOUBLE, F(glide_max_ms), 10, 60000 },
	{ "min_velocity", K_DOUBLE, F(min_velocity), 0, 1e6 },
	{ "max_velocity", K_DOUBLE, F(max_velocity), 1, 1e7 },
	{ "window_ms", K_DOUBLE, F(window_ms), 10, 500 },
	{ "pause_ms", K_DOUBLE, F(pause_ms), 0, 1000 },
	{ "stop_velocity", K_DOUBLE, F(stop_velocity), 0, 1e5 },
	{ "glide_ms", K_REPLACED, 0, 0, 0 },
	{ "gain", K_DOUBLE, F(gain), 0.01, 50 },
	{ "notch_px", K_DOUBLE, F(notch_px), 1, 1000 },
	{ "touchpad_scroll_factor", K_DOUBLE, F(touchpad_scroll_factor), 0.0001, 1000 },
	{ "touchpad_natural", K_BOOL, F(touchpad_natural), 0, 1 },
	{ "reverse", K_BOOL, F(reverse), 0, 1 },
	{ "mouse_scroll_factor", K_DOUBLE, F(mouse_scroll_factor), 0.0001, 1000 },
	{ "mouse_natural", K_BOOL, F(mouse_natural), 0, 1 },
	{ "room_mm", K_DOUBLE, F(room_mm), 0, 5000 },
	{ "lift_hold_ms", K_DOUBLE, F(lift_hold_ms), 0, 2000 },
	{ "settle_ms", K_DOUBLE, F(settle_ms), 0, 1000 },
	{ "accel_curve", K_CURVE, 0, 0, 0 },
	{ "accel_poly", K_POLY, 0, 0, 0 },
	{ "accel_max", K_DOUBLE, F(accel_max), 0, 1e6 },
	{ "accel_window_ms", K_DOUBLE, F(accel_window_ms), 8, 500 },
};

/* "2:0.5 5:2.5 10:10", finger speeds rising; "off" or nothing for no acceleration. */
static int set_curve(struct inertial_config *cfg, const char *v)
{
	double in[ACCEL_MAX_POINTS], out[ACCEL_MAX_POINTS];
	int n = 0;
	const char *p = v;

	if (!strcmp(v, "off") || !*v) {
		cfg->accel_points = 0;
		return 0;
	}
	while (*p) {
		char *end;

		while (*p == ' ' || *p == '\t' || *p == ',')
			p++;
		if (!*p)
			break;
		if (n == ACCEL_MAX_POINTS)
			return -1;
		errno = 0;
		in[n] = strtod(p, &end);
		if (errno || end == p || *end != ':' || !(in[n] > 0) || (n && in[n] <= in[n - 1]))
			return -1;
		p = end + 1;
		out[n] = strtod(p, &end);
		if (errno || end == p || !(out[n] >= 0) || (*end && *end != ' ' && *end != '\t' && *end != ','))
			return -1;
		p = end;
		n++;
	}
	if (!n)
		return -1;
	cfg->accel_points = n;
	memcpy(cfg->accel_in, in, sizeof(in[0]) * n);
	memcpy(cfg->accel_out, out, sizeof(out[0]) * n);
	return 0;
}

/* "c0 c1 c2 ...", lowest power first; "off" or nothing for none. */
static int set_poly(struct inertial_config *cfg, const char *v)
{
	double c[ACCEL_MAX_POLY];
	int n = 0;
	const char *p = v;

	if (!strcmp(v, "off") || !*v) {
		cfg->accel_poly_n = 0;
		accel_prepare(cfg);
		return 0;
	}
	while (*p) {
		char *end;

		while (*p == ' ' || *p == '\t' || *p == ',')
			p++;
		if (!*p)
			break;
		if (n == ACCEL_MAX_POLY)
			return -1;
		errno = 0;
		c[n] = strtod(p, &end);
		if (errno || end == p || !isfinite(c[n]) || (*end && *end != ' ' && *end != '\t' && *end != ','))
			return -1;
		p = end;
		n++;
	}
	if (!n)
		return -1;
	cfg->accel_poly_n = n;
	memcpy(cfg->accel_poly, c, sizeof(c[0]) * n);
	accel_prepare(cfg);
	return 0;
}

static char *trim(char *s)
{
	char *end;

	while (isspace((unsigned char)*s))
		s++;
	end = s + strlen(s);
	while (end > s && isspace((unsigned char)end[-1]))
		*--end = '\0';
	return s;
}

static int set_value(const struct key *k, struct inertial_config *cfg, const char *v)
{
	char *base = (char *)cfg + k->offset;
	char *end;

	switch (k->kind) {
	case K_BOOL:
		if (!strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "on") || !strcmp(v, "1"))
			*(bool *)base = true;
		else if (!strcmp(v, "no") || !strcmp(v, "false") || !strcmp(v, "off") || !strcmp(v, "0"))
			*(bool *)base = false;
		else
			return -1;
		return 0;
	case K_REPLACED:
		return -2;
	case K_CURVE:
		return set_curve(cfg, v);
	case K_POLY:
		return set_poly(cfg, v);
	case K_DOUBLE: {
		double d;

		errno = 0;
		d = strtod(v, &end);
		if (errno || end == v || *end || !(d >= k->min && d <= k->max))
			return -1;
		*(double *)base = d;
		return 0;
	}
	}
	return -1;
}

int inertial_config_parse(FILE *in, struct inertial_config *cfg, FILE *err)
{
	char line[512];
	int lineno = 0, problems = 0;

	while (fgets(line, sizeof(line), in)) {
		char *s, *eq, *key, *value;
		size_t i;

		lineno++;
		if (!strchr(line, '\n') && !feof(in)) {
			int ch;

			while ((ch = fgetc(in)) != EOF && ch != '\n')
				;
			fprintf(err, "config line %d: too long, skipped\n", lineno);
			problems++;
			continue;
		}
		s = trim(line);
		if (!*s || *s == '#')
			continue;
		eq = strchr(s, '=');
		if (!eq) {
			fprintf(err, "config line %d: expected key = value\n", lineno);
			problems++;
			continue;
		}
		*eq = '\0';
		key = trim(s);
		value = trim(eq + 1);
		for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
			if (!strcmp(keys[i].name, key))
				break;
		if (i == sizeof(keys) / sizeof(keys[0])) {
			fprintf(err, "config line %d: unknown key \"%.64s\"\n", lineno, key);
			problems++;
			continue;
		}
		switch (set_value(&keys[i], cfg, value)) {
		case 0:
			break;
		case -2:
			fprintf(err, "config line %d: %s is replaced by glide_min_ms and glide_max_ms; delete this line\n", lineno, key);
			problems++;
			break;
		default:
			fprintf(err, "config line %d: bad value for %s\n", lineno, key);
			problems++;
		}
	}
	return problems;
}

int inertial_config_load(const char *path, struct inertial_config *cfg, FILE *err)
{
	FILE *f;
	int problems;

	inertial_config_defaults(cfg);
	f = fopen(path, "re");
	if (!f)
		return errno == ENOENT ? 0 : -1;
	problems = inertial_config_parse(f, cfg, err);
	fclose(f);
	return problems;
}
