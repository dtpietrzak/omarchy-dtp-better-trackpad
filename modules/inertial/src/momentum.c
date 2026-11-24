#include "momentum.h"

#include <math.h>
#include <string.h>

void inertial_config_defaults(struct inertial_config *cfg)
{
	*cfg = (struct inertial_config){
		.enabled = true,
		.debug = false,
		.glide_min_ms = 500,
		.glide_max_ms = 5000,
		.min_velocity = 150,
		.max_velocity = 8000,
		.window_ms = 80,
		.pause_ms = 120,
		.stop_velocity = 30,
		.gain = 1.0,
		.notch_px = 60,
		.touchpad_scroll_factor = 1.0,
		.touchpad_natural = true,
		.reverse = false,
		.mouse_scroll_factor = 1.0,
		.mouse_natural = false,
		.room_mm = 1000,
		.lift_hold_ms = 300,
		.settle_ms = 160,
		.accel_points = 0,
		.accel_poly_n = 4,
		.accel_poly = { 5.5268774264226614e+000, -7.8567210600358051e-001, 2.9322543375031398e-002,
				-7.2799490720160489e-005 },
		.accel_max = 500,
		.accel_window_ms = 50,
	};
	accel_prepare(cfg);
}

void mo_init(struct momentum *m)
{
	memset(m, 0, sizeof(*m));
}

void mo_feed(struct momentum *m, double t, double dx, double dy)
{
	/* A new scroll while momentum runs takes over from it. */
	m->active = false;
	m->samples[m->head] = (typeof(m->samples[0])){ t, dx, dy };
	m->head = (m->head + 1) % MO_SAMPLES;
	if (m->count < MO_SAMPLES)
		m->count++;
}

bool mo_lift(struct momentum *m, double t, const struct inertial_config *cfg)
{
	double sx = 0, sy = 0, oldest, newest;
	int i, n = 0;

	m->active = false;
	m->vx = m->vy = 0;
	m->last_speed = 0;
	m->reason = MO_NO_STEPS;
	if (!cfg->enabled) {
		m->reason = MO_OFF;
		goto done;
	}
	if (m->count == 0)
		goto done;

	/* The speed is the fingers' average over the window that ended with their last step. */
	newest = m->samples[(m->head - 1 + MO_SAMPLES) % MO_SAMPLES].t;
	oldest = newest;
	for (i = 0; i < m->count; i++) {
		int idx = (m->head - 1 - i + MO_SAMPLES) % MO_SAMPLES;

		if (newest - m->samples[idx].t > cfg->window_ms)
			break;
		sx += m->samples[idx].dx;
		sy += m->samples[idx].dy;
		oldest = m->samples[idx].t;
		n++;
	}

	/* Fingers that rested before lifting meant to stop. How long ago their last step was is
	 * measured to the lift, which libinput reports a little after the fingers actually go. */
	if (t - newest > cfg->pause_ms) {
		m->reason = MO_PAUSED;
		goto done;
	}

	{
		/* Never averaged over less than a few frames, so two steps a millisecond apart can't
		 * read as an enormous speed. */
		double covered = n > 1 ? (newest - oldest) * n / (n - 1) : 8.0; /* n steps cover n intervals, not n - 1 */
		double span = fmax(covered, 30.0) / 1000.0;
		double vx = sx / span, vy = sy / span;
		double speed = hypot(vx, vy);

		m->last_speed = speed;
		if (speed < cfg->min_velocity) {
			m->reason = MO_SLOW;
			goto done;
		}
		if (speed > cfg->max_velocity) {
			vx *= cfg->max_velocity / speed;
			vy *= cfg->max_velocity / speed;
			speed = cfg->max_velocity;
		}
		/* Linear from the slowest flick that coasts to the fastest allowed. */
		{
			double f = cfg->max_velocity > cfg->min_velocity
					   ? (speed - cfg->min_velocity) / (cfg->max_velocity - cfg->min_velocity)
					   : 0.0;

			m->tau = (cfg->glide_min_ms + fmax(0.0, fmin(1.0, f)) * (cfg->glide_max_ms - cfg->glide_min_ms)) / 1000.0;
		}
		m->vx = vx;
		m->vy = vy;
		m->reason = MO_COAST;
		m->active = true;
	}
done:
	m->count = 0;
	return m->active;
}

double mo_current_speed(const struct momentum *m, const struct inertial_config *cfg)
{
	double sx = 0, sy = 0, oldest = 1e18, newest = -1e18;
	int i, n = 0;

	if (m->count == 0)
		return 0;
	newest = m->samples[(m->head - 1 + MO_SAMPLES) % MO_SAMPLES].t;
	for (i = 0; i < m->count; i++) {
		int idx = (m->head - 1 - i + MO_SAMPLES) % MO_SAMPLES;

		if (newest - m->samples[idx].t > cfg->window_ms)
			break;
		sx += m->samples[idx].dx;
		sy += m->samples[idx].dy;
		oldest = m->samples[idx].t;
		n++;
	}
	return hypot(sx, sy) / (fmax(n > 1 ? (newest - oldest) * n / (n - 1) : 8.0, 30.0) / 1000.0);
}

const char *mo_reason_text(enum mo_reason r)
{
	switch (r) {
	case MO_COAST: return "coasts";
	case MO_OFF: return "turned off";
	case MO_NO_STEPS: return "no recent scrolling";
	case MO_PAUSED: return "fingers rested before lifting";
	case MO_SLOW: return "under min_velocity";
	}
	return "";
}

void mo_stop(struct momentum *m)
{
	m->active = false;
	m->vx = m->vy = 0;
}

void mo_cancel(struct momentum *m)
{
	m->active = false;
	m->vx = m->vy = 0;
	m->count = 0;
}

bool mo_step(struct momentum *m, double dt, const struct inertial_config *cfg, double *dx, double *dy)
{
	double tau = m->tau, decay, travelled;

	*dx = *dy = 0;
	if (!m->active)
		return false;
	if (tau <= 0)
		tau = 0.001;
	decay = exp(-dt / tau);
	/* The integral of the speed over the step, not speed * dt, so the total
	 * distance doesn't depend on the tick rate. */
	travelled = tau * (1.0 - decay);
	*dx = m->vx * travelled;
	*dy = m->vy * travelled;
	m->vx *= decay;
	m->vy *= decay;
	if (hypot(m->vx, m->vy) < cfg->stop_velocity) {
		m->active = false;
		m->vx = m->vy = 0;
		return false;
	}
	return true;
}

static double poly(const struct inertial_config *cfg, double x)
{
	double y = 0;

	for (int i = cfg->accel_poly_n - 1; i >= 0; i--)
		y = y * x + cfg->accel_poly[i];
	return y;
}

void accel_prepare(struct inertial_config *cfg)
{
	const double step = 0.01, end = 20000;
	double x = 0;

	cfg->poly_lo = 0;
	cfg->poly_hi = INFINITY;
	if (cfg->accel_poly_n <= 0)
		return;
	/* Down to its first low point, if it starts out falling. */
	while (x < end && poly(cfg, x + step) < poly(cfg, x))
		x += step;
	cfg->poly_lo = x;
	/* Up to its first high point, if it ever turns back down. */
	while (x < end && poly(cfg, x + step) >= poly(cfg, x))
		x += step;
	if (x < end)
		cfg->poly_hi = x;
}

bool accel_on(const struct inertial_config *cfg)
{
	return cfg->accel_poly_n > 0 || cfg->accel_points > 0;
}

double accel_speed(const struct inertial_config *cfg, double v)
{
	int n = cfg->accel_points;
	double px = 0, py = 0, out, slope;

	if (v < 0)
		v = 0;
	if (cfg->accel_poly_n > 0) {
		if (v <= cfg->poly_lo)
			out = cfg->poly_lo > 0 ? poly(cfg, cfg->poly_lo) * v / cfg->poly_lo : poly(cfg, 0);
		else if (v >= cfg->poly_hi)
			out = poly(cfg, cfg->poly_hi);
		else
			out = poly(cfg, v);
		goto cap;
	}
	if (n <= 0)
		return v;
	if (v < 0)
		v = 0;
	for (int i = 0; i < n; i++) {
		if (v <= cfg->accel_in[i]) {
			out = py + (v - px) * (cfg->accel_out[i] - py) / (cfg->accel_in[i] - px);
			goto cap;
		}
		px = cfg->accel_in[i];
		py = cfg->accel_out[i];
	}
	slope = n >= 2 ? (cfg->accel_out[n - 1] - cfg->accel_out[n - 2]) / (cfg->accel_in[n - 1] - cfg->accel_in[n - 2])
		       : cfg->accel_out[0] / cfg->accel_in[0];
	out = py + (v - px) * slope;
cap:
	if (cfg->accel_max > 0 && out > cfg->accel_max)
		out = cfg->accel_max;
	return out > 0 ? out : 0;
}

double accel_gain(const struct inertial_config *cfg, double v)
{
	if (!accel_on(cfg))
		return 1.0;
	if (v < 1e-6) /* the slope where it starts */
		return cfg->accel_poly_n > 0 ? accel_speed(cfg, 1e-3) / 1e-3 : cfg->accel_out[0] / cfg->accel_in[0];
	return accel_speed(cfg, v) / v;
}

void mo_to_wheel(const struct inertial_config *cfg, double dx, double dy, double *rem_x, double *rem_y, int *hx,
		 int *hy)
{
	/* What the compositor would have made of this scroll on the touchpad: a distance
	 * in pixels, positive downwards (and to the right) once its natural-scrolling
	 * setting is applied. */
	double touch_sign = cfg->touchpad_natural ? -1.0 : 1.0;
	double mouse_sign = cfg->mouse_natural ? -1.0 : 1.0;
	double px_x = dx * touch_sign * cfg->gain;
	double px_y = dy * touch_sign * cfg->gain;
	/* A wheel notch is 120 high-resolution units. Wheel-up (positive) scrolls the page
	 * up, which is negative on screen; horizontal is the other way round. The mouse's
	 * own scroll settings are undone, since they are applied again on the way in. */
	double per_px = 120.0 / (cfg->notch_px * mouse_sign * cfg->mouse_scroll_factor);
	double dir = cfg->reverse ? -1.0 : 1.0;
	double wx = *rem_x + dir * px_x * per_px;
	double wy = *rem_y - dir * px_y * per_px;

	*hx = (int)wx; /* truncates toward zero; the rest waits for the next step */
	*hy = (int)wy;
	*rem_x = wx - *hx;
	*rem_y = wy - *hy;
}
