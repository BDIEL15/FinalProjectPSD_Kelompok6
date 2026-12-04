/* detector_test.c -- uji inti detektor C.
 *   ./detector_test                 uji mandiri (segmentasi YUYV sintetis)
 *   ./detector_test --replay x.csv  baca "t,body_y,foot_y,body_n,foot_n" per baris,
 *                                   cetak string event (dipakai tools/detector_compare.py)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cam_accel.h"
#include "detector.h"

static int failures;
static void expect(int c, const char *m)
{
    printf("[%s] %s\n", c ? "PASS" : "FAIL", m);
    failures += !c;
}

static int replay(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return 2; }
    det_params_t p;
    det_params_default(&p);
    det_t d;
    det_init(&d, &p, 320, 240);
    char line[256], ev[256];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned t;
        det_obs_t o;
        memset(&o, 0, sizeof o);
        if (sscanf(line, "%u,%lf,%lf,%d,%d", &t, &o.body_y, &o.foot_y, &o.body_n, &o.foot_n) != 5)
            continue;
        int e = det_update(&d, t, &o);
        if (e && n < 250)
            ev[n++] = (char)e;
    }
    ev[n] = 0;
    printf("%s\n", ev);
    fclose(f);
    return 0;
}

static void paint(uint8_t *img, int w, int rgb_u, int rgb_v, int yv, int x0, int y0, int s)
{
    for (int y = y0; y < y0 + s; y++)
        for (int x = x0; x < x0 + s; x++) {
            uint8_t *p = img + ((size_t)y * w + x) * 2;
            p[0] = (uint8_t)yv;
            p[1] = (x & 1) ? (uint8_t)rgb_v : (uint8_t)rgb_u;
        }
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--replay") == 0)
        return replay(argv[2]);

    enum { W = 320, H = 240 };
    static uint8_t img[W * H * 2];
    for (int i = 0; i < W * H; i++) { img[2 * i] = 100; img[2 * i + 1] = 128; }

    det_params_t p;
    det_params_default(&p);
    det_t d;
    det_init(&d, &p, W, H);
    /* hijau neon (0,255,0): U~54 V~34 ; magenta (255,0,255): U~202 V~222 */
    paint(img, W, d.cu_b, d.cv_b, 150, 100, 60, 10);
    paint(img, W, d.cu_f, d.cv_f, 110, 110, 180, 10);
    det_obs_t o;
    det_find_markers(&d, img, &o);
    expect(o.body_n == 100 && o.foot_n == 100, "piksel penanda terhitung");
    expect(fabs(o.body_y - 64.5) < 1e-9 && fabs(o.foot_y - 184.5) < 1e-9, "centroid y");
    expect(fabs(o.body_x - 104.5) < 1e-9 && fabs(o.foot_x - 114.5) < 1e-9, "centroid x");

    /* piksel gelap (Y < y_min) diabaikan walau warna cocok */
    paint(img, W, d.cu_b, d.cv_b, 20, 200, 100, 10);
    det_find_markers(&d, img, &o);
    expect(o.body_n == 100, "piksel gelap diabaikan");

    /* ROI memotong penanda */
    d.p.roi[3] = 0.5;
    det_find_markers(&d, img, &o);
    expect(o.body_n == 100 && o.foot_n == 0, "ROI membatasi pencarian");

    /* driver akselerator: nilai register harus sama dengan CFG_RESET di cam_accel.vhd
     * (parameter bawaan 320x240) dan dengan tools/ref_cam_accel.py */
    {
        det_t d2;
        det_init(&d2, &p, 320, 240);
        uint32_t w[6];
        cam_accel_cfg_words(&d2, w);
        expect(w[0] == 0x140u && w[1] == 0x01400000u && w[2] == 0x00F00000u &&
               w[3] == 0x2236u && w[4] == 0xDECAu && w[5] == 0x28000384u,
               "cam_accel: nilai register bawaan = CFG_RESET VHDL");
        const uint32_t res[6] = {58, 797, 696, 48, 1608, 1560};   /* kasus 0 ref_cam_accel.py */
        det_obs_t ho;
        cam_accel_obs_from_results(res, &ho);
        expect(ho.body_n == 58 && ho.foot_n == 48 && fabs(ho.body_y - 696.0 / 58) < 1e-12 &&
               fabs(ho.foot_x - 1608.0 / 48) < 1e-12, "cam_accel: hasil -> det_obs_t");

        /* simulasi register akselerator di memori biasa */
        static volatile uint32_t fake[16];
        fake[CAMA_ID / 4] = CAMA_ID_VALUE;
        expect(cam_accel_configure(fake, &d2) == 0 && fake[CAMA_FRAME / 4] == 0x140u,
               "cam_accel: configure menulis register");
        fake[CAMA_STATUS / 4] = 0;
        expect(cam_accel_wait(fake, 10) == -1, "cam_accel: wait timeout bila tidak done");
        fake[CAMA_STATUS / 4] = CAMA_STATUS_DONE;
        expect(cam_accel_wait(fake, 10) == 0, "cam_accel: wait selesai saat done");
    }

    printf(failures ? "%d GAGAL\n" : "SEMUA PASS\n", failures);
    return failures ? 1 : 0;
}
