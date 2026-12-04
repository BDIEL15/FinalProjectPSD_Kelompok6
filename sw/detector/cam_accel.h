/* cam_accel.h -- driver sisi ARM untuk akselerator kamera (hw/vhdl/camera/cam_accel.vhd).
 *
 * Alur per frame: cam_accel_configure (sekali) -> taruh frame YUYV di buffer DMA ->
 * cam_accel_start -> mulai transfer AXI DMA (MM2S, 1 frame) -> cam_accel_wait ->
 * cam_accel_read menghasilkan det_obs_t yang sama dengan det_find_markers() di detector.c,
 * jadi det_update() dan seluruh mesin status tidak berubah.
 * Register = tools/ref_cam_accel.py. Baru diuji sebagai model/simulasi, belum di board.
 */
#ifndef CAM_ACCEL_H
#define CAM_ACCEL_H

#include <stdint.h>

#include "detector.h"

/* Alamat dasar yang disarankan; harus sama dengan Address Editor di block design. */
#ifndef CAM_ACCEL_BASE
#define CAM_ACCEL_BASE 0x43C10000u
#endif

enum {
    CAMA_CTRL = 0x00, CAMA_STATUS = 0x04, CAMA_FRAME = 0x08, CAMA_ROI_X = 0x0C,
    CAMA_ROI_Y = 0x10, CAMA_BODY_UV = 0x14, CAMA_FOOT_UV = 0x18, CAMA_MATCH = 0x1C,
    CAMA_RES = 0x20, CAMA_ID = 0x3C
};
#define CAMA_ID_VALUE      0xCA3A0001u
#define CAMA_CTRL_ENABLE   (1u << 0)
#define CAMA_CTRL_CLEAR    (1u << 1)
#define CAMA_CTRL_IRQ_EN   (1u << 3)
#define CAMA_STATUS_DONE   (1u << 0)
#define CAMA_STATUS_BUSY   (1u << 1)

/* Enam kata nilai register FRAME..MATCH dari parameter detektor (lebar frame genap). */
void cam_accel_cfg_words(const det_t *d, uint32_t words[6]);
/* Hasil (6 kata) -> pengamatan untuk det_update. */
void cam_accel_obs_from_results(const uint32_t res[6], det_obs_t *o);

/* Akses register lewat pointer hasil mmap (lihat platform_linux.c untuk contoh mmap). */
int  cam_accel_configure(volatile uint32_t *regs, const det_t *d);   /* 0 = OK, -1 = ID salah */
void cam_accel_start(volatile uint32_t *regs);
int  cam_accel_wait(volatile uint32_t *regs, uint32_t max_polls);    /* 0 = selesai, -1 = timeout */
void cam_accel_read(volatile uint32_t *regs, det_obs_t *o);          /* baca hasil + clear done */

#endif
