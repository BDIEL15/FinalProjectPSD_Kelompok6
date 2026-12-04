# Pasang Linux + deteksi webcam

Ringkasan: **Linux di microSD dan webcam fisik harus disiapkan di board** (tidak bisa dari kode). Semua kode yang menghubungkan game ke Linux dan webcam sudah ada di repo dan sudah diuji di PC.

## Yang sudah ada di kode

| Bagian | File | Fungsi |
|---|---|---|
| Platform Linux | `sw/platform/platform_linux.c` | mmap register (`/dev/mem` atau `/dev/uioN`), vblank, tombol, baca event lompatan. `main.c` tidak berubah |
| Detektor (inti) | `sw/detector/detector.c` | cari 2 penanda warna di YUYV (U/V), kalibrasi, mesin status SIAP/LOMPAT/MENUNGGU_MENDARAT/HILANG |
| Detektor (kamera) | `sw/detector/detector_cam.c` | V4L2 YUYV 320x240, 2 buffer, thread, antrian `'F'/'L'/'K'`, buka ulang bila webcam dicabut |
| Prototipe laptop | `tools/detector_proto.py` | webcam/video/rekaman mentah, overlay, `c` = kalibrasi ulang |
| Cadangan A | `tools/detector_uart.py` | laptop kirim `'F'/'L'/'K'` lewat USB-UART |
| Skrip board | `sw/linux/` | `webcam_test.sh`, `load_bitstream.sh`, `install.sh`, `jump-to-flap.service` |

Algoritma Python dan C identik; `make -C sw/game check` membandingkan keduanya.

## Langkah 1: Linux di microSD (manual, di board)
Ikuti [MINGGU-1-CHECKLIST-A.md](MINGGU-1-CHECKLIST-A.md) §1-3: image PYNQ Zybo Z7 / Digilent / PetaLinux, jumper boot ke SD, konsol serial 115200 8N1. Kernel harus punya `CONFIG_USB_VIDEO_CLASS` (uvcvideo) dan FPGA Manager. Colok webcam ke port USB Host, pakai adaptor 5 V eksternal.

## Langkah 2: uji webcam
Salin `sw/linux/` ke board, lalu `sh webcam_test.sh`. Cari format **YUYV 320x240** dan fps >= 15 (gate M2). Hasil `cap_320x240.raw` bisa diputar di laptop:

```sh
python tools/detector_proto.py --raw cap_320x240.raw --size 320x240 --fps 30
```

## Langkah 3: tala penanda di laptop (dulu, tanpa board)
```sh
python -m pip install opencv-python numpy
python tools/detector_proto.py                        # webcam laptop
python tools/detector_proto.py --body-rgb 255,128,0   # ganti warna penanda
```
Pasang penanda hijau di badan dan magenta di kaki. Berdiri diam 1 detik (kalibrasi), lalu lompat: terminal mencetak `F`. Jongkok, membungkuk, berjalan tidak boleh memicu. Ubah `--radius`, `--k-up`, `--cooldown-ms` bila perlu.

## Langkah 4: build dan jalankan di board
```sh
make -C sw/game board                     # di board (gcc), atau:
make -C sw/game board CC=arm-linux-gnueabihf-gcc   # cross-compile dari PC
sh sw/linux/load_bitstream.sh system_wrapper.bit.bin   # lihat catatan .bit -> .bit.bin di skrip
sudo JTF_DEBUG=1 sw/game/jump_to_flap     # coba manual dulu
```
Lompatan pertama pada layar menu memulai game (sama dengan BTN0). Variabel lingkungan `JTF_*` (kamera, warna, ROI, UART) dijelaskan di kepala `platform_linux.c` dan `detector_cam.c`. Tanpa webcam (`JTF_CAMERA=none`) game tetap jalan dengan tombol.

Autostart: `sudo sh sw/linux/install.sh system_wrapper.bit.bin`.

## Belum / perlu diperhatikan
- Belum diuji di board dan webcam fisik: hanya di PC (gambar YUYV sintetis, rekaman, register palsu di file). Nilai ambang (`k_up`, `uv_radius`) harus ditala dengan webcam dan ruangan nyata.
- `'L'` dan `'K'` sudah dikirim ke game, tetapi `main.c` (milik C) belum memakainya untuk pause / teks "NO CAMERA".
- `/dev/mem` butuh root dan kernel tanpa `STRICT_DEVMEM`; alternatifnya UIO (`JTF_MEM=/dev/uio0`) dengan device tree overlay.
