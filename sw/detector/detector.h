/* detector.h -- detektor lompatan Jump-to-Flap (versi C untuk board Linux).
 *
 * Algoritma = docs/PLAN-JUMP-TO-FLAP.md §3.4, sama dengan tools/detector_lib.py
 * (kesamaan diuji tools/detector_compare.py). Dua bagian:
 *   - inti murni (detector.c): cari penanda di gambar YUYV + mesin status.
 *     Tanpa I/O, bisa diuji di PC.
 *   - penangkap kamera (detector_cam.c): V4L2 YUYV + thread; hasilnya antrian
 *     event 'F' / 'L' / 'K' yang dibaca lewat detector_poll().
 */
#ifndef DETECTOR_H
#define DETECTOR_H

#include <stdint.h>

typedef enum {
    DET_UNCALIB = 0,   /* BELUM_KALIBRASI */
    DET_READY,         /* SIAP */
    DET_JUMP,          /* LOMPAT */
    DET_WAIT_LAND,     /* MENUNGGU_MENDARAT */
    DET_LOST           /* HILANG */
} det_state_t;

typedef struct {
    /* segmentasi */
    int    body_rgb[3], foot_rgb[3];
    double uv_radius;
    int    y_min;
    int    min_pixels;            /* untuk 320x240, diskala ke ukuran nyata */
    double roi[4];                /* x0,y0,x1,y1 pecahan frame */
    /* filter + kalibrasi */
    double ema, calib_jitter, min_h;
    int    calib_ms;
    /* lompatan */
    double k_up, k_start, peak_drop, k_land;
    int    max_rise_ms, land_frames, cooldown_ms, lost_ms;
    int    wait_land_timeout_ms, jump_timeout_ms;
} det_params_t;

typedef struct {
    double body_y, foot_y, body_x, foot_x;
    int    body_n, foot_n;
} det_obs_t;

typedef struct {
    det_params_t p;
    int      frame_w, frame_h, min_n;
    int      cu_b, cv_b, cu_f, cv_f;   /* pusat warna U/V */
    det_state_t state;
    int      have_seen, have_sm;
    uint32_t t_seen, t_low, t_flap, t_wait;
    double   sm_b, sm_f, ref_b, ref_f, h, peak_b;
    int      land_n;
    /* jendela kalibrasi: min/maks/jumlah, setara dengan daftar sampel di Python */
    int      cal_n;
    uint32_t cal_t0;
    double   cal_bmin, cal_bmax, cal_fmin, cal_fmax, cal_bsum, cal_fsum;
} det_t;

void det_params_default(det_params_t *p);
void det_init(det_t *d, const det_params_t *p, int frame_w, int frame_h);
void det_recalibrate(det_t *d);
/* Cari kedua penanda di gambar YUYV (w*h*2 byte). */
void det_find_markers(const det_t *d, const uint8_t *yuyv, det_obs_t *o);
/* Satu frame. Kembalikan 'F', 'L', 'K', atau 0. */
int  det_update(det_t *d, uint32_t t_ms, const det_obs_t *o);
const char *det_state_name(det_state_t s);

/* ---- penangkap kamera + thread (detector_cam.c) ------------------------- */
/* src = "/dev/video0" (V4L2) atau path file YUYV mentah (replay, mis. hasil
 * v4l2-ctl --stream-to). Parameter dibaca dari variabel lingkungan JTF_*
 * (lihat detector_cam.c). 0 = berjalan, -1 = gagal (game tetap bisa dengan tombol). */
int  detector_start(const char *src, int w, int h);
int  detector_poll(void);              /* -1 tidak ada, atau 'F' / 'L' / 'K' */
det_state_t detector_state(void);
void detector_stop(void);

#endif
