"""Model acuan akselerator kamera hw/vhdl/camera/cam_accel.vhd (bit-exact).

Akselerator menerima aliran piksel 16-bit (byte YUYV dibaca little-endian:
bit 7:0 = Y, bit 15:8 = U pada piksel genap / V pada piksel ganjil), satu piksel
per clock. Untuk tiap pasangan piksel (genap, ganjil) yang berbagi U/V, dua piksel
dicek terhadap dua penanda:

    cocok = (x,y) di dalam ROI  dan  Y >= y_min  dan  (U-cu)^2 + (V-cv)^2 <= r2

dan akumulasinya (per penanda): jumlah piksel, jumlah x, jumlah y. Pada tlast
(akhir frame) hasil dikunci. Centroid = jumlah / jumlah piksel (dibagi oleh ARM).

  python tools/ref_cam_accel.py --selftest
  python tools/ref_cam_accel.py --gen sim/out/cam_cfg.txt sim/out/cam_stim.txt sim/out/cam_exp.txt
"""

import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import detector_lib as dl  # noqa: E402

# Alamat register (byte). Sama dengan hw/vhdl/camera/cam_accel.vhd dan sw/detector/cam_accel.h
REG_CTRL, REG_STATUS, REG_FRAME, REG_ROI_X, REG_ROI_Y = 0x00, 0x04, 0x08, 0x0C, 0x10
REG_BODY_UV, REG_FOOT_UV, REG_MATCH = 0x14, 0x18, 0x1C
REG_RES = 0x20            # 6 kata: body cnt/sumx/sumy, foot cnt/sumx/sumy
REG_ID = 0x3C
ID_VALUE = 0xCA3A0001


def make_cfg(width, roi, body_rgb, foot_rgb, radius, y_min):
    """Pecah parameter detektor menjadi nilai register (dict alamat -> kata 32-bit)."""
    def uv(rgb):
        _, u, v = dl.rgb_to_yuv(*rgb)
        return int(round(u)), int(round(v))
    (bu, bv), (fu, fv) = uv(body_rgb), uv(foot_rgb)
    x0, y0, x1, y1 = roi
    r = int(radius)
    return {
        REG_FRAME: width,
        REG_ROI_X: (x1 << 16) | x0,
        REG_ROI_Y: (y1 << 16) | y0,
        REG_BODY_UV: (bv << 8) | bu,
        REG_FOOT_UV: (fv << 8) | fu,
        REG_MATCH: (y_min << 24) | (r * r),
    }


def words_from_yuyv(raw):
    a = np.frombuffer(raw, dtype=np.uint8)
    return [int(a[i]) | (int(a[i + 1]) << 8) for i in range(0, len(a), 2)]


def accel_frame(words, cfg):
    """Satu frame (daftar kata 16-bit). Kembalikan 6 hasil: [b_cnt,b_sx,b_sy,f_cnt,f_sx,f_sy]."""
    w = cfg[REG_FRAME] & 0x7FF
    x0, x1 = cfg[REG_ROI_X] & 0x7FF, (cfg[REG_ROI_X] >> 16) & 0x7FF
    y0, y1 = cfg[REG_ROI_Y] & 0x7FF, (cfg[REG_ROI_Y] >> 16) & 0x7FF
    bu, bv = cfg[REG_BODY_UV] & 0xFF, (cfg[REG_BODY_UV] >> 8) & 0xFF
    fu, fv = cfg[REG_FOOT_UV] & 0xFF, (cfg[REG_FOOT_UV] >> 8) & 0xFF
    r2 = cfg[REG_MATCH] & 0x3FFFF
    ymin = (cfg[REG_MATCH] >> 24) & 0xFF
    acc = [0] * 6
    x = y = 0
    y_even = u = 0
    for word in words:
        py, pc = word & 0xFF, (word >> 8) & 0xFF
        if x & 1 == 0:
            y_even, u = py, pc
        else:
            for yy, xx in ((y_even, x - 1), (py, x)):
                if not (x0 <= xx < x1 and y0 <= y < y1 and yy >= ymin):
                    continue
                if (u - bu) ** 2 + (pc - bv) ** 2 <= r2:
                    acc[0] += 1; acc[1] += xx; acc[2] += y
                if (u - fu) ** 2 + (pc - fv) ** 2 <= r2:
                    acc[3] += 1; acc[4] += xx; acc[5] += y
        if x == w - 1:
            x, y = 0, y + 1
        else:
            x += 1
    return acc


# -- data uji -------------------------------------------------------------------
def make_frame(rng, w, h, p, variant):
    """Frame YUYV (bytes) dengan latar acak + penanda + kasus tepi."""
    a = np.zeros((h, w, 2), np.uint8)
    a[:, :, 0] = rng.integers(60, 200, (h, w))
    a[:, 0::2, 1] = rng.integers(100, 157, (h, w // 2))      # U latar dekat 128
    a[:, 1::2, 1] = rng.integers(100, 157, (h, w // 2))      # V latar

    def blob(rgb, x0, y0, bw, bh, yval=150):
        _, u, v = dl.rgb_to_yuv(*rgb)
        a[y0:y0 + bh, x0:x0 + bw, 0] = yval
        for x in range(x0, x0 + bw):
            a[y0:y0 + bh, x, 1] = int(round(u)) if x % 2 == 0 else int(round(v))

    if variant == 2:
        a[:, :, 1] = a[:, :, 1] // 2 + 64                    # latar chroma bergeser (dekat radius)
    blob(p.body_rgb, 10 + 3 * variant, 8 + variant, 9, 7)
    blob(p.foot_rgb, 30 - 2 * variant, 30 + variant, 8, 6)
    if variant == 1:
        blob(p.body_rgb, 50, 3, 6, 4, yval=20)               # terlalu gelap: diabaikan
        blob(p.foot_rgb, w - 3, h - 3, 3, 3)                 # di tepi kanan-bawah
    if variant == 2:
        blob(p.body_rgb, 1, 1, 4, 4)                         # di pojok kiri-atas
    # piksel tepat di radius dan radius+1 dari pusat warna penanda badan
    _, bu, bv = dl.rgb_to_yuv(*p.body_rgb)
    bu, bv, r = int(round(bu)), int(round(bv)), int(p.uv_radius)
    a[40, 20, 0] = 150; a[40, 20, 1] = bu + r              # genap: U = cu + r  (V latar)
    a[40, 21, 0] = 150; a[40, 21, 1] = bv                  # genap-ganjil pasangan: V = cv
    a[41, 22, 0] = 150; a[41, 22, 1] = bu
    a[41, 23, 0] = 150; a[41, 23, 1] = bv + r + 1
    return a.tobytes()


def build_cases():
    p = dl.Params()
    w, h = 64, 48
    roi_full = (0, 0, w, h)
    roi_crop = (5, 4, 45, 36)                                 # memotong penanda
    rng = np.random.default_rng(1234)
    cases = []
    for variant, roi in ((0, roi_full), (1, roi_full), (2, roi_crop), (1, roi_crop)):
        cfg = make_cfg(w, roi, p.body_rgb, p.foot_rgb, p.uv_radius, p.y_min)
        cases.append((cfg, make_frame(rng, w, h, p, variant), w, h))
    return cases


def selftest():
    fails = 0

    def check(c, m):
        nonlocal fails
        print(f"[{'PASS' if c else 'FAIL'}] {m}")
        fails += not c

    # 1. model sama dengan detektor yang sudah diuji (detector_lib.observe), per frame
    p = dl.Params()
    for i, (cfg, raw, w, h) in enumerate(build_cases()):
        res = accel_frame(words_from_yuyv(raw), cfg)
        planes = dl.yuyv_to_planes(raw, w, h)
        roi = (cfg[REG_ROI_X] & 0x7FF, cfg[REG_ROI_Y] & 0x7FF,
               (cfg[REG_ROI_X] >> 16) & 0x7FF, (cfg[REG_ROI_Y] >> 16) & 0x7FF)
        ok = True
        for k, rgb in enumerate((p.body_rgb, p.foot_rgb)):
            cx, cy, n = dl.find_marker(planes, rgb, p, roi)
            n_hw, sx, sy = res[3 * k:3 * k + 3]
            ok &= n_hw == n
            if n:
                ok &= abs(sx / n_hw - cx) < 1e-9 and abs(sy / n_hw - cy) < 1e-9
        check(ok, f"kasus {i}: hasil akselerator = detector_lib "
                  f"(badan {res[0]} px, kaki {res[3]} px)")
        check(res[0] > 0 and res[3] > 0, f"kasus {i}: kedua penanda terdeteksi")

    # 2. kasus tepi: radius tepat vs radius+1 (piksel di baris 40-41)
    cfg, raw, w, h = build_cases()[0]
    cfg = dict(cfg)
    cfg[REG_ROI_X] = (w << 16) | 0
    cfg[REG_ROI_Y] = (42 << 16) | 40
    res = accel_frame(words_from_yuyv(raw), cfg)
    check(res[0] >= 1, f"piksel tepat di radius dihitung (n={res[0]})")
    print("SEMUA PASS" if not fails else f"{fails} GAGAL")
    return 1 if fails else 0


def gen(cfg_path, stim_path, exp_path):
    cases = build_cases()
    w, h = cases[0][2], cases[0][3]
    with open(stim_path, "w") as fs, open(exp_path, "w") as fe, open(cfg_path, "w") as fc:
        fs.write(f"{len(cases)} {w * h}\n")
        for cfg, raw, _, _ in cases:
            for word in words_from_yuyv(raw):
                fs.write(f"{word}\n")
            fe.write(" ".join(str(v) for v in accel_frame(words_from_yuyv(raw), cfg)) + "\n")
        # konfigurasi frame pertama diberi lewat AXI; sisanya diganti tb per frame
        for k, (cfg, _, _, _) in enumerate(cases):
            for addr, data in sorted(cfg.items()):
                fc.write(f"{k} {addr} {data >> 16} {data & 0xFFFF}\n")
    print(f"ditulis {len(cases)} frame ({w}x{h}) -> {stim_path}, {exp_path}, {cfg_path}")


if __name__ == "__main__":
    a = sys.argv[1:]
    if a == ["--selftest"]:
        sys.exit(selftest())
    if len(a) == 4 and a[0] == "--gen":
        gen(a[1], a[2], a[3])
        sys.exit(0)
    print(__doc__)
