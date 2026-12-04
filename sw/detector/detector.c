/* detector.c -- inti detektor lompatan (murni, tanpa I/O). Lihat detector.h. */
#include "detector.h"

#include <math.h>
#include <stddef.h>

#define REF_PIXELS (320 * 240)

static void rgb_to_uv(const int rgb[3], int *u, int *v)
{
    double r = rgb[0], g = rgb[1], b = rgb[2];
    *u = (int)lround(128 + (-37.797 * r - 74.203 * g + 112.0 * b) / 255);
    *v = (int)lround(128 + (112.0 * r - 93.786 * g - 18.214 * b) / 255);
}

void det_params_default(det_params_t *p)
{
    *p = (det_params_t){
        .body_rgb = {0, 255, 0}, .foot_rgb = {255, 0, 255},
        .uv_radius = 30.0, .y_min = 40, .min_pixels = 30,
        .roi = {0.0, 0.0, 1.0, 1.0},
        .ema = 0.6, .calib_jitter = 0.0125, .min_h = 0.08, .calib_ms = 1000,
        .k_up = 0.15, .k_start = 0.03, .peak_drop = 0.02, .k_land = 0.08,
        .max_rise_ms = 350, .land_frames = 2, .cooldown_ms = 350, .lost_ms = 700,
        .wait_land_timeout_ms = 3000, .jump_timeout_ms = 1500,
    };
}

void det_init(det_t *d, const det_params_t *p, int frame_w, int frame_h)
{
    d->p = *p;
    d->frame_w = frame_w;
    d->frame_h = frame_h;
    d->min_n = (int)lround((double)p->min_pixels * frame_w * frame_h / REF_PIXELS);
    if (d->min_n < 1)
        d->min_n = 1;
    rgb_to_uv(p->body_rgb, &d->cu_b, &d->cv_b);
    rgb_to_uv(p->foot_rgb, &d->cu_f, &d->cv_f);
    d->have_seen = d->have_sm = 0;
    d->t_seen = 0;
    d->sm_b = d->sm_f = 0;
    det_recalibrate(d);
}

void det_recalibrate(det_t *d)
{
    d->state = DET_UNCALIB;
    d->cal_n = 0;
    d->ref_b = d->ref_f = d->h = 0;
    d->t_low = d->t_flap = d->t_wait = 0;
    d->peak_b = 0;
    d->land_n = 0;
}

const char *det_state_name(det_state_t s)
{
    static const char *const n[] = {"BELUM_KALIBRASI", "SIAP", "LOMPAT",
                                    "MENUNGGU_MENDARAT", "HILANG"};
    return (unsigned)s < 5u ? n[s] : "?";
}

void det_find_markers(const det_t *d, const uint8_t *yuyv, det_obs_t *o)
{
    const det_params_t *p = &d->p;
    int w = d->frame_w, h = d->frame_h;
    int x0 = (int)(p->roi[0] * w), y0 = (int)(p->roi[1] * h);
    int x1 = (int)(p->roi[2] * w), y1 = (int)(p->roi[3] * h);
    int r = (int)p->uv_radius, r2 = r * r;
    long nb = 0, nf = 0;
    long long sbx = 0, sby = 0, sfx = 0, sfy = 0;

    for (int y = y0; y < y1; y++) {
        const uint8_t *row = yuyv + (size_t)y * w * 2;
        for (int x = x0; x < x1; x++) {
            int Y = row[2 * x];
            if (Y < p->y_min)
                continue;
            const uint8_t *pair = row + 2 * (x & ~1);   /* Y0 U Y1 V */
            int U = pair[1], V = pair[3];
            int du = U - d->cu_b, dv = V - d->cv_b;
            if (du * du + dv * dv <= r2) {
                nb++; sbx += x; sby += y;
            }
            du = U - d->cu_f; dv = V - d->cv_f;
            if (du * du + dv * dv <= r2) {
                nf++; sfx += x; sfy += y;
            }
        }
    }
    o->body_n = (int)nb;
    o->foot_n = (int)nf;
    o->body_x = nb ? (double)sbx / (double)nb : 0.0;
    o->body_y = nb ? (double)sby / (double)nb : 0.0;
    o->foot_x = nf ? (double)sfx / (double)nf : 0.0;
    o->foot_y = nf ? (double)sfy / (double)nf : 0.0;
}

static void calibrate(det_t *d, uint32_t t, double by, double fy)
{
    const det_params_t *p = &d->p;
    double jit = p->calib_jitter * d->frame_h;

    if (d->cal_n == 0) {
        d->cal_t0 = t;
        d->cal_bmin = d->cal_bmax = by;
        d->cal_fmin = d->cal_fmax = fy;
        d->cal_bsum = by;
        d->cal_fsum = fy;
        d->cal_n = 1;
    } else {
        double bmin = by < d->cal_bmin ? by : d->cal_bmin;
        double bmax = by > d->cal_bmax ? by : d->cal_bmax;
        double fmin = fy < d->cal_fmin ? fy : d->cal_fmin;
        double fmax = fy > d->cal_fmax ? fy : d->cal_fmax;
        if (bmax - bmin > jit || fmax - fmin > jit) {   /* bergerak: mulai ulang jendela */
            d->cal_t0 = t;
            d->cal_bmin = d->cal_bmax = by;
            d->cal_fmin = d->cal_fmax = fy;
            d->cal_bsum = by;
            d->cal_fsum = fy;
            d->cal_n = 1;
            return;
        }
        d->cal_bmin = bmin; d->cal_bmax = bmax;
        d->cal_fmin = fmin; d->cal_fmax = fmax;
        d->cal_bsum += by;
        d->cal_fsum += fy;
        d->cal_n++;
    }
    if ((int)(t - d->cal_t0) >= p->calib_ms) {
        double rb = d->cal_bsum / d->cal_n, rf = d->cal_fsum / d->cal_n;
        if (rf - rb >= p->min_h * d->frame_h) {
            d->ref_b = rb;
            d->ref_f = rf;
            d->h = rf - rb;
            d->state = DET_READY;
            d->t_low = t;
        }
        d->cal_n = 0;
    }
}

static int ready(det_t *d, uint32_t t, double by, double fy)
{
    const det_params_t *p = &d->p;
    double rise_b = d->ref_b - by, rise_f = d->ref_f - fy;
    if (rise_f <= p->k_start * d->h)
        d->t_low = t;
    double thr = p->k_up * d->h;
    if (rise_b > thr && rise_f > thr && (int)(t - d->t_low) <= p->max_rise_ms) {
        d->state = DET_JUMP;
        d->t_flap = t;
        d->peak_b = by;
        return 'F';
    }
    return 0;
}

static void wait_land(det_t *d, uint32_t t, double fy)
{
    const det_params_t *p = &d->p;
    if (fabs(d->ref_f - fy) <= p->k_land * d->h)
        d->land_n++;
    else
        d->land_n = 0;
    if (d->land_n >= p->land_frames && (int)(t - d->t_flap) >= p->cooldown_ms) {
        d->state = DET_READY;
        d->t_low = t;
    } else if ((int)(t - d->t_wait) > p->wait_land_timeout_ms) {
        det_recalibrate(d);                         /* pemain pindah tempat */
    }
}

static void jump(det_t *d, uint32_t t, double by, double fy)
{
    const det_params_t *p = &d->p;
    if (by < d->peak_b)
        d->peak_b = by;
    if (by > d->peak_b + p->peak_drop * d->h || (int)(t - d->t_flap) > p->jump_timeout_ms) {
        d->state = DET_WAIT_LAND;
        d->t_wait = t;
        d->land_n = 0;
        wait_land(d, t, fy);
    }
}

int det_update(det_t *d, uint32_t t, const det_obs_t *o)
{
    const det_params_t *p = &d->p;
    int ev = 0;

    if (!d->have_seen) {
        d->have_seen = 1;
        d->t_seen = t;
    }
    int visible = o->body_n >= d->min_n && o->foot_n >= d->min_n;
    if (!visible) {
        if (d->state != DET_LOST && (int)(t - d->t_seen) > p->lost_ms) {
            d->state = DET_LOST;
            ev = 'L';
        }
        return ev;
    }

    d->t_seen = t;
    if (!d->have_sm || d->state == DET_LOST) {
        d->have_sm = 1;
        d->sm_b = o->body_y;
        d->sm_f = o->foot_y;
    } else {
        d->sm_b += p->ema * (o->body_y - d->sm_b);
        d->sm_f += p->ema * (o->foot_y - d->sm_f);
    }
    double by = d->sm_b, fy = d->sm_f;

    if (d->state == DET_LOST) {
        det_recalibrate(d);
        d->sm_b = by = o->body_y;
        d->sm_f = fy = o->foot_y;
        ev = 'K';
    }

    switch (d->state) {
    case DET_UNCALIB:   calibrate(d, t, by, fy); break;
    case DET_READY:     { int e = ready(d, t, by, fy); if (e) ev = e; } break;
    case DET_JUMP:      jump(d, t, by, fy); break;
    case DET_WAIT_LAND: wait_land(d, t, fy); break;
    default: break;
    }
    return ev;
}
