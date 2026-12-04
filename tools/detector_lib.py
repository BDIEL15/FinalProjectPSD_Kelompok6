"""Detektor lompatan Jump-to-Flap: inti algoritma (tanpa kamera, tanpa OpenCV).

Algoritma = docs/PLAN-JUMP-TO-FLAP.md §3.4. Dua penanda warna (badan, kaki)
dicari di kanal U/V gambar YUYV, lalu mesin status memutuskan kapan ada satu
lompatan sah. Logika yang sama ada di C: sw/detector/detector.c. Keduanya harus
tetap identik (diuji oleh tools/detector_compare.py).

Event keluaran (kontrak docs/tugas/README.md §3.3):
  'F'  satu lompatan sah
  'L'  penanda hilang
  'K'  penanda kembali terlihat (detektor kalibrasi ulang otomatis)

  python tools/detector_lib.py --selftest
"""

import sys
from dataclasses import dataclass, field

import numpy as np

# Keadaan (nama Indonesia mengikuti Konsep §5)
UNCALIB, READY, JUMP, WAIT_LAND, LOST = range(5)
STATE_NAMES = ["BELUM_KALIBRASI", "SIAP", "LOMPAT", "MENUNGGU_MENDARAT", "HILANG"]

REF_PIXELS = 320 * 240   # min_pixels dinyatakan untuk ukuran ini, diskala ke ukuran nyata


def rgb_to_yuv(r, g, b):
    """RGB (0..255) -> (Y, U, V) BT.601 rentang terbatas, sama dengan YUYV kamera UVC."""
    y = 16 + (65.481 * r + 128.553 * g + 24.966 * b) / 255
    u = 128 + (-37.797 * r - 74.203 * g + 112.0 * b) / 255
    v = 128 + (112.0 * r - 93.786 * g - 18.214 * b) / 255
    return y, u, v


@dataclass
class Params:
    # --- segmentasi ---
    body_rgb: tuple = (0, 255, 0)       # penanda badan (hijau neon)
    foot_rgb: tuple = (255, 0, 255)     # penanda kaki (magenta)
    uv_radius: float = 30.0             # jarak maks di bidang U/V
    y_min: int = 40                     # abaikan piksel gelap (U/V tidak andal)
    min_pixels: int = 30                # jumlah piksel minimal di 320x240
    roi: tuple = (0.0, 0.0, 1.0, 1.0)   # x0,y0,x1,y1 (pecahan lebar/tinggi)
    # --- filter ---
    ema: float = 0.6                    # bobot sampel baru
    # --- kalibrasi ---
    calib_ms: int = 1000
    calib_jitter: float = 0.0125        # x tinggi frame: batas goyang saat diam
    min_h: float = 0.08                 # x tinggi frame: jarak badan-kaki minimal
    # --- lompatan (semua relatif ke h_ref = jarak badan-kaki saat berdiri) ---
    k_up: float = 0.15                  # kedua penanda harus naik > k_up * h_ref
    k_start: float = 0.03               # kaki dianggap "mulai lepas" di atas ini
    max_rise_ms: int = 350              # naik sebanyak k_up harus tercapai secepat ini
    peak_drop: float = 0.02             # turun sebesar ini dari puncak = lewat puncak
    k_land: float = 0.08                # kaki dalam +-k_land * h_ref = mendarat
    land_frames: int = 2
    cooldown_ms: int = 350
    lost_ms: int = 700
    wait_land_timeout_ms: int = 3000
    jump_timeout_ms: int = 1500


@dataclass
class Obs:
    """Pengamatan satu frame: posisi y (piksel) dan jumlah piksel tiap penanda."""
    body_y: float = 0.0
    foot_y: float = 0.0
    body_n: int = 0
    foot_n: int = 0


class JumpDetector:
    def __init__(self, params=None, frame_h=240, frame_w=320):
        self.p = params or Params()
        self.frame_h = frame_h
        self.min_n = max(1, int(round(self.p.min_pixels * frame_w * frame_h / REF_PIXELS)))
        self.reset()

    def reset(self):
        self.state = UNCALIB
        self.t_seen = None
        self.sm_b = self.sm_f = None
        self.buf = []
        self.ref_b = self.ref_f = self.h = 0.0
        self.t_low = 0
        self.t_flap = 0
        self.t_wait = 0
        self.peak_b = 0.0
        self.land_n = 0

    def recalibrate(self):
        t_seen, sm_b, sm_f = self.t_seen, self.sm_b, self.sm_f
        self.reset()
        self.t_seen, self.sm_b, self.sm_f = t_seen, sm_b, sm_f

    # -- satu frame; kembalikan 'F' / 'L' / 'K' atau None ----------------------
    def update(self, t_ms, obs):
        p = self.p
        ev = None
        if self.t_seen is None:
            self.t_seen = t_ms
        visible = obs.body_n >= self.min_n and obs.foot_n >= self.min_n

        if not visible:
            if self.state != LOST and t_ms - self.t_seen > p.lost_ms:
                self.state = LOST
                ev = 'L'
            return ev

        self.t_seen = t_ms
        if self.sm_b is None or self.state == LOST:
            self.sm_b, self.sm_f = obs.body_y, obs.foot_y
        else:
            self.sm_b += p.ema * (obs.body_y - self.sm_b)
            self.sm_f += p.ema * (obs.foot_y - self.sm_f)
        by, fy = self.sm_b, self.sm_f

        if self.state == LOST:
            self.recalibrate()
            self.sm_b, self.sm_f = obs.body_y, obs.foot_y
            by, fy = self.sm_b, self.sm_f
            ev = 'K'

        if self.state == UNCALIB:
            self._calibrate(t_ms, by, fy)
        elif self.state == READY:
            ev = self._ready(t_ms, by, fy) or ev
        elif self.state == JUMP:
            self._jump(t_ms, by, fy)
        elif self.state == WAIT_LAND:
            self._wait_land(t_ms, by, fy)
        return ev

    def _calibrate(self, t, by, fy):
        p = self.p
        jit = p.calib_jitter * self.frame_h
        self.buf.append((t, by, fy))
        bs = [s[1] for s in self.buf]
        fs = [s[2] for s in self.buf]
        if max(bs) - min(bs) > jit or max(fs) - min(fs) > jit:
            self.buf = [(t, by, fy)]            # bergerak: mulai ulang jendela
            return
        if t - self.buf[0][0] >= p.calib_ms:
            rb = sum(bs) / len(bs)
            rf = sum(fs) / len(fs)
            if rf - rb >= p.min_h * self.frame_h:
                self.ref_b, self.ref_f, self.h = rb, rf, rf - rb
                self.state = READY
                self.t_low = t
            self.buf = []

    def _ready(self, t, by, fy):
        p = self.p
        rise_b = self.ref_b - by
        rise_f = self.ref_f - fy
        if rise_f <= p.k_start * self.h:
            self.t_low = t
        thr = p.k_up * self.h
        if rise_b > thr and rise_f > thr and t - self.t_low <= p.max_rise_ms:
            self.state = JUMP
            self.t_flap = t
            self.peak_b = by
            return 'F'
        return None

    def _jump(self, t, by, fy):
        p = self.p
        self.peak_b = min(self.peak_b, by)
        if by > self.peak_b + p.peak_drop * self.h or t - self.t_flap > p.jump_timeout_ms:
            self.state = WAIT_LAND
            self.t_wait = t
            self.land_n = 0
            self._wait_land(t, by, fy)

    def _wait_land(self, t, by, fy):
        p = self.p
        if abs(self.ref_f - fy) <= p.k_land * self.h:
            self.land_n += 1
        else:
            self.land_n = 0
        if self.land_n >= p.land_frames and t - self.t_flap >= p.cooldown_ms:
            self.state = READY
            self.t_low = t
        elif t - self.t_wait > p.wait_land_timeout_ms:
            self.recalibrate()                  # pemain pindah tempat


# -- segmentasi penanda --------------------------------------------------------
def yuyv_to_planes(raw, w, h):
    """Byte YUYV (h*w*2) -> (Y, U, V) masing-masing h x w."""
    a = np.frombuffer(raw, dtype=np.uint8, count=w * h * 2).reshape(h, w, 2)
    y = a[:, :, 0]
    u = np.repeat(a[:, 0::2, 1], 2, axis=1)
    v = np.repeat(a[:, 1::2, 1], 2, axis=1)
    return y, u, v


def bgr_to_planes(bgr):
    """Frame BGR OpenCV -> (Y, U, V) BT.601 rentang terbatas (seperti YUYV kamera)."""
    f = bgr.astype(np.float32)
    b, g, r = f[:, :, 0], f[:, :, 1], f[:, :, 2]
    y = 16 + (65.481 * r + 128.553 * g + 24.966 * b) / 255
    u = 128 + (-37.797 * r - 74.203 * g + 112.0 * b) / 255
    v = 128 + (112.0 * r - 93.786 * g - 18.214 * b) / 255
    return (np.clip(y, 0, 255).astype(np.uint8),
            np.clip(u, 0, 255).astype(np.uint8),
            np.clip(v, 0, 255).astype(np.uint8))


def find_marker(planes, rgb, params, roi_px):
    """Cari satu penanda. Kembalikan (cx, cy, jumlah_piksel) dalam koordinat frame."""
    y, u, v = planes
    x0, y0, x1, y1 = roi_px
    _, cu, cv_ = rgb_to_yuv(*rgb)
    du = u[y0:y1, x0:x1].astype(np.int32) - int(round(cu))
    dv = v[y0:y1, x0:x1].astype(np.int32) - int(round(cv_))
    r = int(params.uv_radius)
    mask = (du * du + dv * dv <= r * r) & (y[y0:y1, x0:x1] >= params.y_min)
    n = int(mask.sum())
    if n == 0:
        return 0.0, 0.0, 0
    ys, xs = np.nonzero(mask)
    return float(xs.mean()) + x0, float(ys.mean()) + y0, n


def roi_pixels(params, w, h):
    rx0, ry0, rx1, ry1 = params.roi
    return int(rx0 * w), int(ry0 * h), int(rx1 * w), int(ry1 * h)


def observe(planes, params):
    """(Y,U,V) -> (Obs, (bx,by), (fx,fy)) untuk satu frame."""
    h, w = planes[0].shape
    roi = roi_pixels(params, w, h)
    bx, by, bn = find_marker(planes, params.body_rgb, params, roi)
    fx, fy, fn = find_marker(planes, params.foot_rgb, params, roi)
    return Obs(by, fy, bn, fn), (bx, by), (fx, fy)


# -- skenario sintetis (dipakai selftest Python dan pembanding C) -------------
FPS = 30
H_FRAME = 240
BODY_REF, FOOT_REF = 80.0, 200.0     # h_ref = 120 px


def _rng_noise(seed):
    s = [seed & 0xFFFFFFFF]

    def nxt():
        s[0] = (s[0] * 1664525 + 1013904223) & 0xFFFFFFFF
        return ((s[0] >> 16) & 0xFF) / 255.0 * 2.0 - 1.0     # -1..1
    return nxt


def build_scenario():
    """Aliran pengamatan 30 fps. Kembalikan (daftar (t, body_y, foot_y, bn, fn), string event)."""
    noise = _rng_noise(7)
    rows = []
    state = {"i": 0}

    def emit(by, fy, visible=True):
        t = int(round(state["i"] * 1000 / FPS))
        n = 120 if visible else 0
        rows.append((t, by + noise(), fy + noise(), n, n))
        state["i"] += 1

    def stand(sec):
        for _ in range(int(sec * FPS)):
            emit(BODY_REF, FOOT_REF)

    def jump(peak=30.0, sec=0.5):
        n = int(sec * FPS)
        for k in range(1, n + 1):
            s = k / n
            d = 4 * peak * s * (1 - s)
            emit(BODY_REF - d, FOOT_REF - d)

    def squat(depth=40.0, sec=1.0):
        n = int(sec * FPS)
        for k in range(1, n + 1):
            s = k / n
            d = depth * (1 - abs(2 * s - 1))
            emit(BODY_REF + d, FOOT_REF)

    def bend(depth=20.0, sec=1.0):
        n = int(sec * FPS)
        for k in range(1, n + 1):
            s = k / n
            emit(BODY_REF + depth * (1 - abs(2 * s - 1)), FOOT_REF)

    def walk(sec=3.0):
        import math
        for k in range(int(sec * FPS)):
            ph = 2 * math.pi * 2.0 * k / FPS
            emit(BODY_REF + 3 * math.sin(2 * ph), FOOT_REF - 15 * max(0.0, math.sin(ph)))

    def arms(sec=1.0):
        stand(sec)                      # penanda di badan/kaki tidak bergerak

    def tiptoe(sec=2.0):                # naik pelan: bukan lompatan
        n = int(sec * FPS)
        for k in range(1, n + 1):
            d = 25.0 * min(1.0, k / n * 2)
            emit(BODY_REF - d, FOOT_REF - d)
        for k in range(n):
            emit(BODY_REF - 25.0 * (1 - k / n), FOOT_REF - 25.0 * (1 - k / n))

    def lost(sec):
        for _ in range(int(sec * FPS)):
            emit(0, 0, visible=False)

    stand(2.0)                          # kalibrasi
    jump()                              # F
    stand(1.0)
    squat()                             # tidak ada
    stand(1.0)
    bend()                              # tidak ada
    arms()
    walk()                              # tidak ada
    stand(1.0)
    tiptoe()                            # tidak ada
    stand(1.0)
    jump(); stand(0.4); jump()          # F F (lompat beruntun)
    stand(1.0)
    lost(1.5)                           # L
    stand(2.0)                          # K lalu kalibrasi ulang
    jump()                              # F
    stand(0.5)
    expected = "FFFLKF"
    return rows, expected


def run_rows(det, rows):
    events = []
    for t, by, fy, bn, fn in rows:
        e = det.update(t, Obs(by, fy, bn, fn))
        if e:
            events.append(e)
    return "".join(events)


def selftest():
    fails = 0

    def check(cond, msg):
        nonlocal fails
        print(f"[{'PASS' if cond else 'FAIL'}] {msg}")
        fails += not cond

    rows, expected = build_scenario()
    got = run_rows(JumpDetector(Params(), H_FRAME), rows)
    check(got == expected, f"skenario lengkap: event '{got}' (seharusnya '{expected}')")

    # segmentasi: dua kotak warna di frame YUYV sintetis
    p = Params()
    w, h = 320, 240
    planes = [np.full((h, w), 100, np.uint8), np.full((h, w), 128, np.uint8),
              np.full((h, w), 128, np.uint8)]
    for rgb, (x0, y0) in ((p.body_rgb, (100, 60)), (p.foot_rgb, (110, 180))):
        yy, uu, vv = rgb_to_yuv(*rgb)
        planes[0][y0:y0 + 10, x0:x0 + 10] = int(yy)
        planes[1][y0:y0 + 10, x0:x0 + 10] = int(round(uu))
        planes[2][y0:y0 + 10, x0:x0 + 10] = int(round(vv))
    o, (bx, by), (fx, fy) = observe(planes, p)
    check(o.body_n == 100 and o.foot_n == 100, f"piksel penanda terhitung (b={o.body_n}, k={o.foot_n})")
    check(abs(by - 64.5) < 0.01 and abs(fy - 184.5) < 0.01, f"centroid y badan={by:.1f}, kaki={fy:.1f}")
    check(abs(bx - 104.5) < 0.01 and abs(fx - 114.5) < 0.01, "centroid x benar")

    # YUYV mentah -> bidang yang sama
    raw = bytearray(w * h * 2)
    a = np.frombuffer(raw, np.uint8).reshape(h, w, 2)
    a[:, :, 0] = planes[0]
    a[:, 0::2, 1] = planes[1][:, 0::2]
    a[:, 1::2, 1] = planes[2][:, 1::2]
    o2, _, (fx2, fy2) = observe(yuyv_to_planes(bytes(raw), w, h), p)
    check(o2.body_n == 100 and abs(fy2 - 184.5) < 0.01, "jalur YUYV mentah sama dengan jalur bidang")

    print("SEMUA PASS" if not fails else f"{fails} GAGAL")
    return 1 if fails else 0


if __name__ == "__main__":
    if sys.argv[1:] == ["--selftest"]:
        sys.exit(selftest())
    print(__doc__)
