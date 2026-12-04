#!/bin/sh
# Uji webcam di board (Checklist minggu 1 §4). Jalankan: sh webcam_test.sh [/dev/video0]
# Hasil ditempel ke docs/bukti/A/ untuk laporan.
DEV=${1:-/dev/video0}
echo "== uname";           uname -a
echo "== lsusb";           lsusb 2>/dev/null || echo "(lsusb tidak ada: apt install usbutils)"
echo "== dmesg uvc/usb";   dmesg | grep -i -E "uvc|usb" | tail -20
echo "== /dev/video*";     ls -l /dev/video* 2>&1
command -v v4l2-ctl >/dev/null || { echo "v4l2-ctl tidak ada: apt install v4l-utils"; exit 1; }
echo "== perangkat";       v4l2-ctl --list-devices
echo "== format";          v4l2-ctl -d "$DEV" --list-formats-ext
for SIZE in 320x240 640x480; do
  W=${SIZE%x*}; H=${SIZE#*x}
  echo "== fps nyata $SIZE YUYV (90 frame)"
  v4l2-ctl -d "$DEV" --set-fmt-video=width=$W,height=$H,pixelformat=YUYV >/dev/null
  START=$(date +%s.%N)
  v4l2-ctl -d "$DEV" --stream-mmap --stream-count=90 --stream-to=/tmp/cap_$SIZE.raw 2>&1 | tail -1
  END=$(date +%s.%N)
  echo "fps ~ $(echo "90 / ($END - $START)" | bc -l 2>/dev/null | cut -c1-5)"
  ls -l /tmp/cap_$SIZE.raw
done
echo "Rekaman /tmp/cap_320x240.raw bisa dilihat di laptop:"
echo "  python tools/detector_proto.py --raw cap_320x240.raw --size 320x240 --headless"
