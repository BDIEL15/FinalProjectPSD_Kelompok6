/* platform_linux.c -- lib platform untuk Linux di ARM Zynq (Zybo Z7).
 *
 * Register grafis dipetakan dengan mmap:
 *   - /dev/mem pada GFX_BASE (default; butuh root), atau
 *   - /dev/uioN (JTF_MEM=/dev/uio0, tanpa root; overlay device tree `uio_pdrv_genirq`).
 * Tombol dibaca dari STATUS[7:4] (sama dengan versi bare-metal).
 * Input lompatan: detektor webcam (sw/detector/) berjalan di thread sendiri dan
 * event 'F'/'L'/'K' dibaca lewat uart_read_flap(), jadi main.c tidak berubah.
 * Cadangan A (detektor di laptop): JTF_UART=/dev/ttyUSB0 membaca byte dari serial itu.
 *
 * Variabel lingkungan (semua opsional):
 *   JTF_MEM          path pemetaan register (default /dev/mem)
 *   JTF_CAMERA       sumber kamera (default /dev/video0; "none" = tanpa kamera;
 *                    file YUYV mentah = putar ulang rekaman)
 *   JTF_CAM_SIZE     "320x240" (default)
 *   JTF_UART         serial untuk Cadangan A (jangan /dev/ttyPS0 bila itu konsol login)
 *   JTF_SOFT_VBLANK  1 = vblank dari timer 60 Hz (uji tanpa bitstream)
 * Parameter detektor: lihat sw/detector/detector_cam.c.
 */
#define _GNU_SOURCE
#include "platform.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "../detector/detector.h"
#include "../game/regs.h"

static volatile uint32_t *regs;
static int soft_vblank;
static int serial_fd = -1;
static uint32_t soft_frame;
static struct timespec soft_next;

uint32_t time_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static int open_serial(const char *path)
{
    int fd = open(path, O_RDONLY | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        perror(path);
        return -1;
    }
    struct termios t;
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t);
        cfsetispeed(&t, B115200);
        cfsetospeed(&t, B115200);
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &t);
    }
    return fd;
}

static uint32_t frame_now(void)
{
    return STATUS_FRAME(regs[REG_IDX(REG_STATUS)]);
}

int gfx_open(void)
{
    const char *path = getenv("JTF_MEM");
    const char *s;
    if (!path)
        path = "/dev/mem";
    soft_vblank = (s = getenv("JTF_SOFT_VBLANK")) && s[0] == '1';

    int fd = open(path, O_RDWR | O_SYNC);
    if (fd < 0) {
        perror(path);
        fprintf(stderr, "Butuh root untuk /dev/mem, atau pakai JTF_MEM=/dev/uio0.\n");
        return -1;
    }
    off_t off = strcmp(path, "/dev/mem") == 0 ? (off_t)GFX_BASE : 0;
    void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
    close(fd);
    if (m == MAP_FAILED) {
        perror("mmap");
        return -1;
    }
    regs = (volatile uint32_t *)m;
    fprintf(stderr, "Jump-to-Flap: register grafis %s @ 0x%08x%s\n", path,
            off ? (unsigned)GFX_BASE : 0u, soft_vblank ? " (vblank tiruan)" : "");

    if (!soft_vblank) {
        /* frame_count harus berjalan (~60 Hz); bila tidak, bitstream belum dimuat. */
        uint32_t f0 = frame_now();
        int ok = 0;
        for (int i = 0; i < 100 && !ok; i++) {
            usleep(2000);
            ok = frame_now() != f0;
        }
        if (!ok) {
            fprintf(stderr, "GAGAL: frame_count tidak berubah. Bitstream sudah dimuat? "
                            "(lihat docs/PASANG-LINUX-WEBCAM.md)\n");
            return -1;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &soft_next);

    /* input: detektor webcam, atau serial dari laptop (Cadangan A) */
    const char *cam = getenv("JTF_CAMERA");
    if (!cam)
        cam = "/dev/video0";
    if (strcmp(cam, "none") != 0) {
        int w = 320, h = 240;
        if ((s = getenv("JTF_CAM_SIZE")))
            sscanf(s, "%dx%d", &w, &h);
        if (detector_start(cam, w, h) != 0)
            fprintf(stderr, "Peringatan: detektor tidak jalan, hanya tombol board.\n");
    }
    if ((s = getenv("JTF_UART")))
        serial_fd = open_serial(s);
    return 0;
}

void gfx_write(uint32_t offset, uint32_t v)
{
    if (REG_IDX(offset) < REG_COUNT && offset != REG_STATUS)
        regs[REG_IDX(offset)] = v;
}

uint32_t gfx_read(uint32_t offset)
{
    return regs[REG_IDX(offset) % REG_COUNT];
}

void gfx_commit(void)
{
    regs[REG_IDX(REG_CTRL)] = CTRL_ENABLE | CTRL_COMMIT;
}

void gfx_wait_vblank(void)
{
    if (soft_vblank) {
        soft_next.tv_nsec += 16666667L;
        if (soft_next.tv_nsec >= 1000000000L) {
            soft_next.tv_nsec -= 1000000000L;
            soft_next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &soft_next, NULL);
        soft_frame++;
        return;
    }
    uint32_t f0 = frame_now();
    uint32_t t0 = time_ms();
    while (frame_now() == f0) {
        if (time_ms() - t0 > 100)       /* jaga-jaga: jangan menggantung selamanya */
            return;
        usleep(200);
    }
}

uint32_t btn_read(void)
{
    return STATUS_BTN(regs[REG_IDX(REG_STATUS)]);
}

int uart_read_flap(void)
{
    int c = detector_poll();
    if (c >= 0)
        return c;
    if (serial_fd >= 0) {
        unsigned char b;
        if (read(serial_fd, &b, 1) == 1)
            return b;
    }
    return -1;
}
