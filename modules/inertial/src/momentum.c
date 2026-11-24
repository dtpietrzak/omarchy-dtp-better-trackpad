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
		.pause_ms = 60,
		.stop_velocity = 30,
		.gain = 1.0,
		.notch_px = 60,
		.touchpad_scroll_factor = 1.0,
		.touchpad_natural = true,
		.mouse_scroll_factor = 1.0,
		.mouse_natural = false,
	};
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
	double sx = 0, sy = 0, oldest = t, newest = -1e18;
	int i;

	m->active = false;
	m->vx = m->vy = 0;
	m->last_speed = 0;
	if (!cfg->enabled)
		goto done;

	for (i = 0; i < m->count; i++) {
		int idx = (m->head - 1 - i + MO_SAMPLES) % MO_SAMPLES;
		double st = m->samples[idx].t;

		if (t - st > cfg->window_ms)
			break;
		sx += m->samples[idx].dx;
		sy += m->samples[idx].dy;
		if (st < oldest)
			oldest = st;
		if (st > newest)
			newest = st;
	}
	/* Nothing recent, or the fingers rested before lifting: they stopped it. */
	if (newest < 0 || t - newest > cfg->pause_ms)
		goto done;

	{
		/* Average over the window, but never over less than a few frames, so two
		 * samples a millisecond apart can't read as an enormous speed. */
		double span = fmax(t - oldest, 30.0) / 1000.0;
		double vx = sx / span, vy = sy / span;
		double speed = hypot(vx, vy);

		m->last_speed = speed;
		if (speed < cfg->min_velocity)
			goto done;
		if (speed > cfg->max_velocity) {
			vx *= cfg->max_velocity / speed;
			vy *= cfg->max_velocity / speed;
		}
		/* Linear from the slowest flick that coasts to the fastest allowed. */
		double f = cfg->max_velocity > cfg->min_velocity
				   ? (fmin(speed, cfg->max_velocity) - cfg->min_velocity) / (cfg->max_velocity - cfg->min_velocity)
				   : 0.0;
		double glide = cfg->glide_min_ms + fmax(0.0, fmin(1.0, f)) * (cfg->glide_max_ms - cfg->glide_min_ms);

		m->tau = glide / 1000.0;
		m->vx = vx;
		m->vy = vy;
		m->active = true;
	}
done:
	m->count = 0;
	return m->active;
}

double mo_current_speed(const struct momentum *m, const struct inertial_config *cfg)
{
	double sx = 0, sy = 0, oldest = 1e18, newest = -1e18;
	int i;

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
	}
	return hypot(sx, sy) / (fmax(newest - oldest, 30.0) / 1000.0);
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
	double wx = *rem_x + px_x * per_px;
	double wy = *rem_y - px_y * per_px;

	*hx = (int)wx; /* truncates toward zero; the rest waits for the next step */
	*hy = (int)wy;
	*rem_x = wx - *hx;
	*rem_y = wy - *hy;
}
