/* detector_cam.c -- penangkap kamera (V4L2 YUYV) + thread detektor.
 *
 * Thread ini: ambil frame -> det_find_markers -> det_update -> antrian event.
 * Game membaca antrian lewat detector_poll() (dipanggil dari platform_linux.c).
 *
 * Sumber:
 *   "/dev/videoN"  webcam UVC, YUYV, 2 buffer mmap (antrean frame lama sekecil mungkin).
 *   path lain      file YUYV mentah w*h*2 byte per frame (hasil
 *                  `v4l2-ctl --stream-to=cap.raw`), diputar ulang berulang kali.
 *
 * Variabel lingkungan (semua opsional):
 *   JTF_BODY_RGB="r,g,b"  JTF_FOOT_RGB="r,g,b"  JTF_RADIUS=30
 *   JTF_ROI="x0,y0,x1,y1" (pecahan 0..1)        JTF_K_UP=0.15  JTF_COOLDOWN_MS=350
 *   JTF_RAW_FPS=30     fps rekaman mentah (basis waktu detektor)
 *   JTF_RAW_SPEED=1    kecepatan putar ulang (10 = 10x lebih cepat, 0 = secepatnya)
 *   JTF_DEBUG=1  cetak perubahan status + fps ke stderr
 *
 * Kamera dicabut / macet: antrian diberi 'L', lalu dicoba dibuka lagi tiap 1 detik;
 * begitu pulih, detektor mulai dari kalibrasi dan antrian diberi 'K'.
 */
#define _GNU_SOURCE
#include "detector.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define QLEN 32

static pthread_t th;
static pthread_mutex_t qmu = PTHREAD_MUTEX_INITIALIZER;
static char queue[QLEN];
static int qhead, qcount;
static volatile int running;
static volatile det_state_t cur_state = DET_UNCALIB;
static det_params_t params;
static char src_path[256];
static int req_w, req_h;
static int debug;

static void q_push(char c)
{
    pthread_mutex_lock(&qmu);
    if (qcount == QLEN) {                  /* penuh: buang yang tertua */
        qhead = (qhead + 1) % QLEN;
        qcount--;
    }
    queue[(qhead + qcount) % QLEN] = c;
    qcount++;
    pthread_mutex_unlock(&qmu);
}

int detector_poll(void)
{
    int c = -1;
    pthread_mutex_lock(&qmu);
    if (qcount) {
        c = (unsigned char)queue[qhead];
        qhead = (qhead + 1) % QLEN;
        qcount--;
    }
    pthread_mutex_unlock(&qmu);
    return c;
}

det_state_t detector_state(void) { return cur_state; }

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

/* ---- parameter dari lingkungan ------------------------------------------ */
static void env_rgb(const char *name, int out[3])
{
    const char *s = getenv(name);
    int r, g, b;
    if (s && sscanf(s, "%d,%d,%d", &r, &g, &b) == 3) {
        out[0] = r; out[1] = g; out[2] = b;
    }
}

static void params_from_env(det_params_t *p)
{
    det_params_default(p);
    env_rgb("JTF_BODY_RGB", p->body_rgb);
    env_rgb("JTF_FOOT_RGB", p->foot_rgb);
    const char *s;
    if ((s = getenv("JTF_RADIUS")))      p->uv_radius = atof(s);
    if ((s = getenv("JTF_K_UP")))        p->k_up = atof(s);
    if ((s = getenv("JTF_COOLDOWN_MS"))) p->cooldown_ms = atoi(s);
    if ((s = getenv("JTF_ROI"))) {
        double a, b, c, d;
        if (sscanf(s, "%lf,%lf,%lf,%lf", &a, &b, &c, &d) == 4) {
            p->roi[0] = a; p->roi[1] = b; p->roi[2] = c; p->roi[3] = d;
        }
    }
}

/* ---- sumber frame -------------------------------------------------------- */
typedef struct {
    int fd, w, h, is_raw;
    FILE *raw;
    uint8_t *buf[2];
    size_t len[2];
    uint8_t *rawbuf;
    uint32_t raw_i;
    double raw_fps, raw_speed;
} cam_t;

static void cam_close(cam_t *c)
{
    if (c->is_raw) {
        if (c->raw) fclose(c->raw);
        free(c->rawbuf);
    } else if (c->fd >= 0) {
        enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(c->fd, VIDIOC_STREAMOFF, &t);
        for (int i = 0; i < 2; i++)
            if (c->buf[i]) munmap(c->buf[i], c->len[i]);
        close(c->fd);
    }
    memset(c, 0, sizeof *c);
    c->fd = -1;
}

static int cam_open(cam_t *c)
{
    memset(c, 0, sizeof *c);
    c->fd = -1;
    if (strncmp(src_path, "/dev/video", 10) != 0) {          /* replay file YUYV */
        c->is_raw = 1;
        c->w = req_w; c->h = req_h;
        const char *s = getenv("JTF_RAW_FPS");
        c->raw_fps = s && atof(s) > 0 ? atof(s) : 30.0;
        s = getenv("JTF_RAW_SPEED");
        c->raw_speed = s ? atof(s) : 1.0;          /* 0 = secepatnya */
        c->raw = fopen(src_path, "rb");
        c->rawbuf = malloc((size_t)c->w * c->h * 2);
        if (!c->raw || !c->rawbuf) { cam_close(c); return -1; }
        return 0;
    }
    c->fd = open(src_path, O_RDWR | O_NONBLOCK);
    if (c->fd < 0) { perror(src_path); return -1; }

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = (unsigned)req_w;
    f.fmt.pix.height = (unsigned)req_h;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    f.fmt.pix.field = V4L2_FIELD_ANY;
    if (ioctl(c->fd, VIDIOC_S_FMT, &f) < 0) { perror("VIDIOC_S_FMT"); cam_close(c); return -1; }
    if (f.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        fprintf(stderr, "detektor: kamera tidak mendukung YUYV\n");
        cam_close(c); return -1;
    }
    c->w = (int)f.fmt.pix.width;
    c->h = (int)f.fmt.pix.height;
    if ((int)f.fmt.pix.bytesperline != c->w * 2) {
        fprintf(stderr, "detektor: bytesperline %u tidak didukung\n", f.fmt.pix.bytesperline);
        cam_close(c); return -1;
    }

    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof sp);
    sp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    sp.parm.capture.timeperframe.numerator = 1;
    sp.parm.capture.timeperframe.denominator = 30;
    ioctl(c->fd, VIDIOC_S_PARM, &sp);                       /* gagal tidak fatal */

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof rb);
    rb.count = 2;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(c->fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 2) {
        perror("VIDIOC_REQBUFS"); cam_close(c); return -1;
    }
    for (unsigned i = 0; i < 2; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof b);
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (ioctl(c->fd, VIDIOC_QUERYBUF, &b) < 0) { perror("QUERYBUF"); cam_close(c); return -1; }
        c->len[i] = b.length;
        c->buf[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd, b.m.offset);
        if (c->buf[i] == MAP_FAILED) { c->buf[i] = NULL; perror("mmap"); cam_close(c); return -1; }
        if (ioctl(c->fd, VIDIOC_QBUF, &b) < 0) { perror("QBUF"); cam_close(c); return -1; }
    }
    enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(c->fd, VIDIOC_STREAMON, &t) < 0) { perror("STREAMON"); cam_close(c); return -1; }
    return 0;
}

/* Satu frame. Kembalikan pointer YUYV (valid sampai cam_release), NULL = gagal/habis.
 * *idx dipakai cam_release; *t_ms = cap waktu frame. */
static const uint8_t *cam_grab(cam_t *c, int *idx, uint32_t *t_ms)
{
    size_t need = (size_t)c->w * c->h * 2;
    if (c->is_raw) {
        if (fread(c->rawbuf, 1, need, c->raw) != need) {
            rewind(c->raw);                                  /* ulang dari awal */
            if (fread(c->rawbuf, 1, need, c->raw) != need)
                return NULL;
        }
        if (c->raw_speed > 0)
            usleep((useconds_t)(1e6 / (c->raw_fps * c->raw_speed)));
        *t_ms = (uint32_t)(c->raw_i++ * 1000.0 / c->raw_fps);   /* waktu = fps rekaman */
        *idx = -1;
        return c->rawbuf;
    }
    struct pollfd pfd = {.fd = c->fd, .events = POLLIN};
    int r = poll(&pfd, 1, 1500);
    if (r <= 0)
        return NULL;                                         /* timeout = kamera macet */
    struct v4l2_buffer b;
    memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    if (ioctl(c->fd, VIDIOC_DQBUF, &b) < 0)
        return NULL;
    if (b.bytesused < need || (b.flags & V4L2_BUF_FLAG_ERROR)) {   /* frame rusak: lewati */
        ioctl(c->fd, VIDIOC_QBUF, &b);
        *idx = -2;
        return c->buf[0];
    }
    *idx = (int)b.index;
    *t_ms = now_ms();
    return c->buf[b.index];
}

static void cam_release(cam_t *c, int idx)
{
    if (idx < 0 || c->is_raw)
        return;
    struct v4l2_buffer b;
    memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = (unsigned)idx;
    ioctl(c->fd, VIDIOC_QBUF, &b);
}

/* ---- thread -------------------------------------------------------------- */
static void *worker(void *arg)
{
    (void)arg;
    cam_t cam;
    det_t det;
    int cam_ok = 0, down_reported = 0;
    uint32_t frames = 0, t_fps = now_ms();
    det_state_t last = (det_state_t)-1;

    cam.fd = -1;
    while (running) {
        if (!cam_ok) {
            if (cam_open(&cam) == 0) {
                det_init(&det, &params, cam.w, cam.h);
                cam_ok = 1;
                fprintf(stderr, "detektor: %s %dx%d YUYV\n", src_path, cam.w, cam.h);
                if (down_reported) { q_push('K'); down_reported = 0; }
            } else {
                if (!down_reported) { q_push('L'); down_reported = 1; }
                sleep(1);
                continue;
            }
        }
        int idx = -1;
        uint32_t t = 0;
        const uint8_t *img = cam_grab(&cam, &idx, &t);
        if (!img) {                                          /* kamera lepas / macet */
            fprintf(stderr, "detektor: kamera tidak mengirim frame, buka ulang\n");
            cam_close(&cam);
            cam_ok = 0;
            q_push('L');
            down_reported = 1;
            continue;
        }
        if (idx == -2)
            continue;
        det_obs_t o;
        det_find_markers(&det, img, &o);
        cam_release(&cam, idx);
        int ev = det_update(&det, t, &o);
        if (ev)
            q_push((char)ev);
        cur_state = det.state;
        if (debug) {
            if (ev || det.state != last)
                fprintf(stderr, "detektor: t=%u %s%s%c (badan %d px, kaki %d px)\n", t,
                        det_state_name(det.state), ev ? "  event " : "", ev ? ev : ' ',
                        o.body_n, o.foot_n);
            last = det.state;
            frames++;
            if (now_ms() - t_fps >= 5000) {
                fprintf(stderr, "detektor: %.1f fps\n", frames * 1000.0 / (now_ms() - t_fps));
                frames = 0;
                t_fps = now_ms();
            }
        }
    }
    cam_close(&cam);
    return NULL;
}

int detector_start(const char *src, int w, int h)
{
    if (running)
        return 0;
    snprintf(src_path, sizeof src_path, "%s", src);
    req_w = w; req_h = h;
    debug = getenv("JTF_DEBUG") != NULL;
    params_from_env(&params);
    qhead = qcount = 0;
    running = 1;
    if (pthread_create(&th, NULL, worker, NULL) != 0) {
        running = 0;
        return -1;
    }
    return 0;
}

void detector_stop(void)
{
    if (!running)
        return;
    running = 0;
    pthread_join(th, NULL);
}
