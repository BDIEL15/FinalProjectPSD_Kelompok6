/* cam_accel.c -- driver akselerator kamera. Lihat cam_accel.h. */
#include "cam_accel.h"

void cam_accel_cfg_words(const det_t *d, uint32_t w[6])
{
    const det_params_t *p = &d->p;
    uint32_t x0 = (uint32_t)(p->roi[0] * d->frame_w), y0 = (uint32_t)(p->roi[1] * d->frame_h);
    uint32_t x1 = (uint32_t)(p->roi[2] * d->frame_w), y1 = (uint32_t)(p->roi[3] * d->frame_h);
    uint32_t r = (uint32_t)p->uv_radius;
    w[0] = (uint32_t)d->frame_w;
    w[1] = (x1 << 16) | x0;
    w[2] = (y1 << 16) | y0;
    w[3] = ((uint32_t)d->cv_b << 8) | (uint32_t)d->cu_b;
    w[4] = ((uint32_t)d->cv_f << 8) | (uint32_t)d->cu_f;
    w[5] = ((uint32_t)p->y_min << 24) | (r * r);
}

void cam_accel_obs_from_results(const uint32_t res[6], det_obs_t *o)
{
    o->body_n = (int)res[0];
    o->foot_n = (int)res[3];
    o->body_x = res[0] ? (double)res[1] / res[0] : 0.0;
    o->body_y = res[0] ? (double)res[2] / res[0] : 0.0;
    o->foot_x = res[3] ? (double)res[4] / res[3] : 0.0;
    o->foot_y = res[3] ? (double)res[5] / res[3] : 0.0;
}

int cam_accel_configure(volatile uint32_t *regs, const det_t *d)
{
    uint32_t w[6];
    if (regs[CAMA_ID / 4] != CAMA_ID_VALUE)
        return -1;
    cam_accel_cfg_words(d, w);
    for (int i = 0; i < 6; i++)
        regs[(CAMA_FRAME / 4) + i] = w[i];
    regs[CAMA_CTRL / 4] = 0;               /* tready = 0 sampai cam_accel_start */
    return 0;
}

void cam_accel_start(volatile uint32_t *regs)
{
    regs[CAMA_CTRL / 4] = CAMA_CTRL_ENABLE | CAMA_CTRL_CLEAR;
}

int cam_accel_wait(volatile uint32_t *regs, uint32_t max_polls)
{
    while (max_polls--) {
        if (regs[CAMA_STATUS / 4] & CAMA_STATUS_DONE)
            return 0;
    }
    return -1;
}

void cam_accel_read(volatile uint32_t *regs, det_obs_t *o)
{
    uint32_t res[6];
    for (int i = 0; i < 6; i++)
        res[i] = regs[(CAMA_RES / 4) + i];
    regs[CAMA_CTRL / 4] = CAMA_CTRL_ENABLE | CAMA_CTRL_CLEAR;   /* hapus done, tetap enable */
    cam_accel_obs_from_results(res, o);
}
