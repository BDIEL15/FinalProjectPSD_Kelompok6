# Akselerator input kamera (`cam_accel`)

Blok VHDL di PL yang memproses piksel kamera: memisahkan dua penanda warna (badan, kaki) di kanal U/V dan menghitung **jumlah piksel + jumlah x + jumlah y** tiap penanda, 1 piksel per clock. ARM hanya membaca 6 register dan membagi untuk mendapat centroid. Hasilnya `det_obs_t` yang sama dengan `det_find_markers()` (C), jadi mesin status detektor tidak berubah.

| File | Isi |
|---|---|
| `hw/vhdl/camera/cam_accel.vhd` | akselerator (AXI4-Stream 16 bit masuk, AXI4-Lite untuk register) |
| `sim/vhdl/tb_cam_accel.vhd` | testbench: AXI + stream dengan jeda acak, 4 frame, dibandingkan dengan Python |
| `tools/ref_cam_accel.py` | model acuan bit-exact; `--selftest` membandingkannya dengan `detector_lib.py` |
| `sw/detector/cam_accel.[ch]` | driver ARM: susun register, tunggu selesai, baca hasil |

Register map: kepala `cam_accel.vhd` (= `sw/detector/cam_accel.h` = `tools/ref_cam_accel.py`).

## Status verifikasi (jujur)
- **Sudah lulus:** model Python = `detector_lib.py` (4 kasus, termasuk piksel tepat di radius, ROI memotong penanda, piksel gelap); driver C = nilai reset VHDL.
- **Belum dijalankan:** `cam_accel.vhd` dan `tb_cam_accel.vhd` **belum disimulasikan** (ditulis tanpa GHDL). Jalankan di laptop dan perbaiki bila ada error sintaks:
  ```powershell
  powershell -ExecutionPolicy Bypass -File sim/run_vhdl.ps1 -Only cam
  ```
  Harus diakhiri `TB_CAM_ACCEL PASS`.
- **Belum disintesis** di Vivado dan belum diuji di board.

## Memasang di block design (`hw/scripts/build_system.tcl`)
Belum saya ubah, karena tidak bisa saya validasi. Yang perlu ditambah:
1. **`cam_accel`** sebagai module reference (seperti `gfx_top`), clock = clock AXI 25 MHz (frame 320x240 = 3,1 ms), reset = `peripheral_aresetn`.
2. **AXI DMA** (Xilinx IP): hanya **MM2S**, Scatter Gather **mati**, **Stream Data Width = 16**, Buffer Length Register >= 18 bit (frame 320x240x2 = 153.600 byte). `M_AXIS_MM2S` -> `s_axis_*` `cam_accel` (tdata, tvalid, tready, tlast).
3. PS7: aktifkan **S_AXI_HP0** (DMA membaca DDR) dan hubungkan `M_AXI_MM2S` DMA ke sana. Register DMA ke `M_AXI_GP0` lewat interconnect (tambah satu port).
4. Address Editor: `cam_accel` di `0x43C10000` (sama dengan `CAM_ACCEL_BASE`), AXI DMA di alamat bebas lain.
5. Setelah itu `validate_bd_design`, lalu `build_system.tcl` seperti biasa.

## Pemakaian di ARM (urutan per frame)
1. `cam_accel_configure(regs, &det)` sekali (lebar frame harus **genap**, mis. 320).
2. Salin frame YUYV dari buffer V4L2 ke buffer DMA (memori fisik berurutan, mis. `udmabuf` atau CMA; flush cache).
3. `cam_accel_start(regs)`, mulai transfer DMA MM2S sepanjang frame, `cam_accel_wait(regs, ...)`.
4. `cam_accel_read(regs, &obs)` lalu `det_update(&det, t_ms, &obs)`.

## Catatan realistis
- Detektor C di ARM sudah dianggarkan < 20 ms per frame; akselerator ini menurunkan beban CPU tetapi menambah satu salinan frame (~0,3 ms) dan kerja DMA. Manfaat utamanya: CPU bebas untuk game, dan porsi rancangan digital di proyek bertambah.
- Belum disambungkan ke `detector_cam.c` (jalur DMA dan buffer fisik hanya bisa diuji di board). Detektor perangkat lunak tetap jalur bawaan.
