"""Prototipe detektor lompatan dengan webcam (Python + OpenCV).

Sumber gambar: webcam (--camera 0), file video (--video x.avi), atau rekaman
YUYV mentah dari board (--raw cap.raw --size 320x240; hasil v4l2-ctl --stream-to).
Penanda: badan = hijau, kaki = magenta (ubah dengan --body-rgb / --foot-rgb).

  python tools/detector_proto.py                       # webcam 0, jendela live
  python tools/detector_proto.py --video uji.avi --headless
  python tools/detector_proto.py --uart COM5           # kirim 'F'/'L'/'K' ke board (Cadangan A)
                                                       # (sama dengan tools/detector_uart.py)
Tombol di jendela: c = kalibrasi ulang, q / Esc = keluar.
"""

import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import detector_lib as dl  # noqa: E402


def parse_args(argv=None, uart_required=False):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    src = ap.add_mutually_exclusive_group()
    src.add_argument("--camera", type=int, default=0, help="indeks webcam (default 0)")
    src.add_argument("--video", help="file video untuk diputar ulang")
    src.add_argument("--raw", help="file YUYV mentah (lihat --size)")
    ap.add_argument("--size", default="320x240", help="ukuran proses / ukuran file --raw")
    ap.add_argument("--fps", type=float, default=30.0, help="fps untuk --raw dan penghitung waktu video")
    ap.add_argument("--uart", metavar="PORT", required=uart_required,
                    help="port serial USB-UART Zybo (115200 8N1)")
    ap.add_argument("--headless", action="store_true", help="tanpa jendela, cetak event saja")
    ap.add_argument("--body-rgb", default="0,255,0")
    ap.add_argument("--foot-rgb", default="255,0,255")
    ap.add_argument("--radius", type=float, default=30.0, help="radius warna di bidang U/V")
    ap.add_argument("--roi", default="0,0,1,1", help="x0,y0,x1,y1 sebagai pecahan frame")
    ap.add_argument("--k-up", type=float, default=0.15)
    ap.add_argument("--cooldown-ms", type=int, default=350)
    return ap.parse_args(argv)


def make_params(a):
    def tup(s, cast):
        return tuple(cast(x) for x in s.split(","))
    return dl.Params(body_rgb=tup(a.body_rgb, int), foot_rgb=tup(a.foot_rgb, int),
                     uv_radius=a.radius, roi=tup(a.roi, float), k_up=a.k_up,
                     cooldown_ms=a.cooldown_ms)


def frames(a, w, h):
    """Hasilkan (t_ms, (Y,U,V), bgr_atau_None)."""
    import numpy as np
    if a.raw:
        size = w * h * 2
        with open(a.raw, "rb") as f:
            i = 0
            while True:
                buf = f.read(size)
                if len(buf) < size:
                    return
                yield int(i * 1000 / a.fps), dl.yuyv_to_planes(buf, w, h), None
                i += 1
    import cv2
    cap = cv2.VideoCapture(a.video if a.video else a.camera)
    if not a.video:
        cap.set(cv2.CAP_PROP_FRAME_WIDTH, w)
        cap.set(cv2.CAP_PROP_FRAME_HEIGHT, h)
        cap.set(cv2.CAP_PROP_BUFFERSIZE, 2)
    if not cap.isOpened():
        sys.exit("kamera/video tidak bisa dibuka")
    t0 = time.monotonic()
    i = 0
    while True:
        ok, bgr = cap.read()
        if not ok:
            return
        if bgr.shape[1] != w or bgr.shape[0] != h:
            bgr = cv2.resize(bgr, (w, h))
        # video: waktu dari nomor frame (bisa diputar ulang deterministik)
        t = int(i * 1000 / a.fps) if a.video else int((time.monotonic() - t0) * 1000)
        i += 1
        yield t, dl.bgr_to_planes(bgr), np.ascontiguousarray(bgr)


def draw(cv2, bgr, det, o, b_xy, f_xy, params, last_flap_ms, t):
    h, w = bgr.shape[:2]
    x0, y0, x1, y1 = dl.roi_pixels(params, w, h)
    cv2.rectangle(bgr, (x0, y0), (x1 - 1, y1 - 1), (200, 200, 200), 1)
    if o.body_n >= det.min_n:
        cv2.circle(bgr, (int(b_xy[0]), int(b_xy[1])), 6, (0, 255, 0), 2)
    if o.foot_n >= det.min_n:
        cv2.circle(bgr, (int(f_xy[0]), int(f_xy[1])), 6, (255, 0, 255), 2)
    if det.state in (dl.READY, dl.JUMP, dl.WAIT_LAND):
        for ref, col in ((det.ref_b, (0, 255, 0)), (det.ref_f, (255, 0, 255))):
            cv2.line(bgr, (0, int(ref)), (12, int(ref)), col, 2)
    cv2.putText(bgr, dl.STATE_NAMES[det.state], (6, 16), cv2.FONT_HERSHEY_SIMPLEX, 0.5, (255, 255, 255), 1)
    if t - last_flap_ms < 400:
        cv2.putText(bgr, "FLAP!", (w // 2 - 40, h // 2), cv2.FONT_HERSHEY_SIMPLEX, 1.2, (0, 0, 255), 3)


def run(a):
    w, h = (int(x) for x in a.size.lower().split("x"))
    params = make_params(a)
    det = dl.JumpDetector(params, frame_h=h, frame_w=w)
    ser = None
    if a.uart:
        import serial   # pip install pyserial
        ser = serial.Serial(a.uart, 115200, timeout=0)
    cv2 = None
    if not a.headless:
        import cv2
    counts = {"F": 0, "L": 0, "K": 0}
    last_flap = -10**9
    last_state = None
    for t, planes, bgr in frames(a, w, h):
        o, b_xy, f_xy = dl.observe(planes, params)
        ev = det.update(t, o)
        if ev:
            counts[ev] += 1
            print(f"{t / 1000:8.3f} s  {ev}   ({dl.STATE_NAMES[det.state]})", flush=True)
            if ser:
                ser.write(ev.encode())
            if ev == 'F':
                last_flap = t
        elif det.state != last_state and a.headless is False:
            print(f"{t / 1000:8.3f} s  -> {dl.STATE_NAMES[det.state]}", flush=True)
        last_state = det.state
        if cv2 is not None and bgr is not None:
            draw(cv2, bgr, det, o, b_xy, f_xy, params, last_flap, t)
            cv2.imshow("Jump-to-Flap detektor", cv2.resize(bgr, None, fx=2, fy=2))
            k = cv2.waitKey(1) & 0xFF
            if k in (27, ord("q")):
                break
            if k == ord("c"):
                det.recalibrate()
    print(f"selesai: FLAP={counts['F']} HILANG={counts['L']} KEMBALI={counts['K']}")
    return counts


if __name__ == "__main__":
    run(parse_args())
