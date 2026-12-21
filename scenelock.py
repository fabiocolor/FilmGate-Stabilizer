#!/usr/bin/env python3
"""FilmGate SceneLock: stabilise a shot on the picture itself, for shots where the frame edges
and the perforations cannot be trusted (heavy weave, damaged borders, film curl).

FilmGate Stabilizer normally follows the frame edges or the perforations, never the picture.
SceneLock is the exception, chosen per shot. It works in three stages:

  1. Rigid pose graph. SIFT on the flake- and dirt-masked picture, matched between frames 1-24
     apart; a pure rotation and shift per pair, solved for all frames at once (Huber IRLS).
     Then three passes of rigid ECC against the median of the shot, attaching frames SIFT
     could not link by band-pass correlation. The horizon can be levelled.
  2. Rigid polish. Two passes of pairwise ECC (frames 1-8 apart) on band-pass pictures, on the
     static part of the scene, solved again for all frames.
  3. Stain-proof polish and bounded film-curl unwarp. Two passes of the pairwise polish with a
     band-pass (DoG) static mask, then two passes of a per-frame affine fit to the static scene,
     accepted only when clearly better than rigid and within 3.2% strain; the mean strain is
     normalised so the picture keeps its size and aspect on average.

The result is a FilmGate Stabilizer tracking file (version 4: an affine map per frame), which the
plugin and fgs_cli replay with Use Frame Numbers, resampling each frame once from the source.

By default the shot keeps its camera move (--mode follow): every frame stays, on average, where and
how it sits on the source (position, pan, tilt of the frame), and only the fast part of its
movement (shake, rotation wobble) and the film-curl warp are taken out; levelling has no effect.
--mode locked holds the scene still. Nothing is destroyed: every run also writes a restore
tracking file, the exact inverse of each frame's map. Applied to the stabilised frames it puts
every frame back where it was on the source, with all of its original movement, for example after
cleaning the shot stabilised. The report lists, frame by frame, what was taken out.

The defaults scale with the image. A difficult shot can be tuned by hand: the anchor frame, where
to look for the frame lines and the picture's sides, and which frames the stage-1 template
prefers are options. See docs/SCENELOCK.md.
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import re
from pathlib import Path

import cv2
import numpy as np


# ------------------------------------------------------------ helpers

def to_u8(im: np.ndarray) -> np.ndarray:
    if im.dtype == np.uint16:
        return (im >> 8).astype(np.uint8)
    if im.dtype == np.uint8:
        return im
    return np.clip(im * 255.0 if im.dtype.kind == "f" else im, 0, 255).astype(np.uint8)


def se2_mat(theta: float, tx: float, ty: float) -> np.ndarray:
    c, s = np.cos(theta), np.sin(theta)
    return np.array([[c, -s, tx], [s, c, ty], [0.0, 0.0, 1.0]], dtype=np.float64)


def rigid(M: np.ndarray) -> np.ndarray:
    """Re-orthogonalise to an exact rotation and shift (scale 1)."""
    return se2_mat(float(np.arctan2(M[1, 0], M[0, 0])), float(M[0, 2]), float(M[1, 2]))


def kabsch_se2(src_pts: np.ndarray, dst_pts: np.ndarray) -> tuple[float, float, float]:
    """Exact rotation and shift (scale 1) mapping src_pts -> dst_pts."""
    mu_s = src_pts.mean(axis=0)
    mu_d = dst_pts.mean(axis=0)
    H = (src_pts - mu_s).T @ (dst_pts - mu_d)
    U, _, Vt = np.linalg.svd(H)
    Rm = Vt.T @ U.T
    if np.linalg.det(Rm) < 0:
        Vt[-1, :] *= -1
        Rm = Vt.T @ U.T
    theta = float(np.arctan2(Rm[1, 0], Rm[0, 0]))
    t = mu_d - Rm @ mu_s
    return theta, float(t[0]), float(t[1])


def prep_dog(im_u8: np.ndarray, clahe) -> np.ndarray:
    """Band-pass difference of Gaussians on CLAHE luma: removes colour and exposure stains, keeps structure."""
    g = clahe.apply(cv2.cvtColor(im_u8, cv2.COLOR_BGR2GRAY)).astype(np.float32) / 255.0
    d = cv2.GaussianBlur(g, (0, 0), 1.5) - cv2.GaussianBlur(g, (0, 0), 10.0)
    return np.clip(d / (3.0 * (float(d.std()) + 1e-5)), -1.0, 1.0).astype(np.float32)


def gaussian_smooth_1d(y: np.ndarray, sigma: float = 10.0) -> np.ndarray:
    """Gaussian smoothing with linearly extrapolated ends, so a pan keeps its speed at the ends."""
    n = len(y)
    rad = int(np.ceil(3.5 * sigma))
    slope_l = float(np.polyfit(np.arange(min(15, n)), y[: min(15, n)], 1)[0])
    slope_r = float(np.polyfit(np.arange(min(15, n)), y[-min(15, n):], 1)[0])
    pad_l = y[0] + slope_l * np.arange(-rad, 0, dtype=np.float64)
    pad_r = y[-1] + slope_r * np.arange(1, rad + 1, dtype=np.float64)
    yp = np.concatenate([pad_l, y, pad_r])
    x = np.arange(-rad, rad + 1, dtype=np.float64)
    k = np.exp(-0.5 * (x / sigma) ** 2)
    k /= k.sum()
    return np.convolve(yp, k, mode="valid")


def load_frames(input_dir: str, pattern: str) -> tuple[list[np.ndarray], list[str]]:
    paths = sorted(glob.glob(os.path.join(input_dir, pattern)))
    if not paths:
        raise FileNotFoundError(f"No files matching {pattern} in {input_dir}")
    frames, names = [], []
    for p in paths:
        im = cv2.imread(p, cv2.IMREAD_UNCHANGED)
        if im is None:
            raise RuntimeError(f"Failed to read {p}")
        if im.ndim == 2:
            im = cv2.cvtColor(im, cv2.COLOR_GRAY2BGR)
        elif im.shape[2] == 4:
            im = im[:, :, :3]
        frames.append(im)
        names.append(os.path.basename(p))
    return frames, names


# ------------------------------------------------------------ geometry (masks only, never the correction)

class Geometry:
    """Where the picture is on each frame, used only to mask borders, perforations and the
    neighbouring frames out of the matching. Defaults scale with the image; exact values
    can be given."""

    def __init__(self, args, W: int, H: int):
        self.mode = args.aperture_mode
        self.W, self.H = W, H
        self.pitch = args.pitch
        self.ap_w = args.aperture_w or (int(round(W * 0.62)) if self.mode == "filmstrip" else W)
        self.ap_h = args.aperture_h or (max(64, self.pitch - 19) if self.mode == "filmstrip" else H)
        pair = lambda s, d: tuple(int(v) for v in s.split(",")) if s else d
        self.line_cols = pair(args.line_columns, (int(W * 0.22), int(W * 0.70)))
        mid = (H - self.pitch) // 2
        self.top_search = pair(args.top_line_search, (max(12, mid - 60), max(13, min(H - self.pitch - 10, mid + 50))))
        self.left_search = pair(args.left_side_search, (int(W * 0.12), int(W * 0.19)))
        self.right_search = pair(args.right_side_search, (int(W * 0.74), int(W * 0.815)))
        self.side_width = pair(args.side_width, (self.ap_w - 11, self.ap_w + 39))
        self.box = tuple(float(v) for v in args.aperture_box.split(",")) if args.aperture_box else None

    def boxes(self, u8_frames: list[np.ndarray]) -> list[tuple[float, float, float, float]]:
        N, W, H = len(u8_frames), self.W, self.H
        if self.mode == "full":
            x0, y0 = (W - self.ap_w) / 2.0, (H - self.ap_h) / 2.0
            return [(x0, y0, x0 + self.ap_w, y0 + self.ap_h)] * N
        if self.mode == "box":
            if self.box is None:
                raise ValueError("--aperture-mode box needs --aperture-box x0,y0,x1,y1")
            return [self.box] * N
        # Filmstrip: the two dark frame lines one pitch apart in a
        # high-passed row profile (immune to dark stains), then the picture's left and right sides.
        AP_W, AP_H, PITCH = self.ap_w, self.ap_h, self.pitch
        half = AP_W / 2.0 + 6.0
        boxes = []
        for im in u8_frames:
            g = cv2.cvtColor(im, cv2.COLOR_BGR2GRAY).astype(np.float32)
            vprof = np.median(g[:, self.line_cols[0]:self.line_cols[1]], axis=1)
            vlow = cv2.GaussianBlur(vprof.reshape(-1, 1), (1, 61), 18.0).ravel()
            vhp = vprof - vlow
            best_score, best_yt = 1e9, (self.top_search[0] + self.top_search[1]) // 2
            for yt in range(self.top_search[0], self.top_search[1]):
                yb = yt + PITCH
                if yb + 6 >= H:
                    continue
                s = float(vhp[yt - 4: yt + 5].mean() + vhp[yb - 4: yb + 5].mean())
                if s < best_score:
                    best_score, best_yt = s, yt
            yt_ref = best_yt - 8 + int(np.argmin(vhp[best_yt - 8: best_yt + 9]))
            yb_guess = min(H - 9, yt_ref + PITCH)
            yb_ref = yb_guess - 8 + int(np.argmin(vhp[yb_guess - 8: yb_guess + 9]))
            yc = 0.5 * (yt_ref + yb_ref)
            y1, y2 = max(0, int(yc - 200)), min(H, int(yc + 200))
            hprof = np.median(g[y1:y2, :], axis=0)
            grad = np.gradient(cv2.GaussianBlur(hprof.reshape(1, -1), (1, 15), 2.0).ravel())
            xl = self.left_search[0] + int(np.argmax(grad[self.left_search[0]:self.left_search[1]]))
            xr = self.right_search[0] + int(np.argmin(grad[self.right_search[0]:self.right_search[1]]))
            if self.side_width[0] <= xr - xl <= self.side_width[1]:
                xc = 0.5 * (xl + xr)
            else:
                xc = (xl + half) if grad[xl] >= -grad[xr] else (xr - half)
            boxes.append((xc - AP_W / 2.0, yc - AP_H / 2.0, xc + AP_W / 2.0, yc + AP_H / 2.0))
        arr = np.array(boxes, dtype=np.float64)
        med_xc = np.median(0.5 * (arr[:, 0] + arr[:, 2]))
        for k in range(N):
            if abs(0.5 * (arr[k, 0] + arr[k, 2]) - med_xc) > 28:
                yc = 0.5 * (arr[k, 1] + arr[k, 3])
                boxes[k] = (med_xc - AP_W / 2.0, yc - AP_H / 2.0, med_xc + AP_W / 2.0, yc + AP_H / 2.0)
        return boxes


def build_clean_mask(im_u8: np.ndarray, box, inset: int = 20) -> np.ndarray:
    """255 = clean picture pixel: inside the picture, not a white emulsion flake or black dirt."""
    H, W = im_u8.shape[:2]
    mask = np.zeros((H, W), dtype=np.uint8)
    x0, y0 = max(0, int(round(box[0])) + inset), max(0, int(round(box[1])) + inset)
    x1, y1 = min(W, int(round(box[2])) - inset), min(H, int(round(box[3])) - inset)
    mask[y0:y1, x0:x1] = 255
    lab = cv2.cvtColor(im_u8, cv2.COLOR_BGR2LAB).astype(np.float32)
    L = lab[..., 0] * (100.0 / 255.0)
    C = np.hypot(lab[..., 1] - 128.0, lab[..., 2] - 128.0)
    gray = cv2.cvtColor(im_u8, cv2.COLOR_BGR2GRAY)
    flake = ((L > 84.0) & (C < 12.0)) | (gray > 222)
    dark = gray < 18
    bad = cv2.dilate((flake | dark).astype(np.uint8) * 255, np.ones((11, 11), np.uint8))
    mask[bad > 0] = 0
    return mask


def recentre(M: np.ndarray, boxes) -> tuple[np.ndarray, tuple[int, int]]:
    """Move the canvas tightly around every frame's picture (done again after each stage)."""
    pts = []
    for k, (x0, y0, x1, y1) in enumerate(boxes):
        cor = np.array([[x0, y0, 1], [x1, y0, 1], [x0, y1, 1], [x1, y1, 1]], dtype=np.float64).T
        pts.append((M[k] @ cor)[:2])
    pts = np.hstack(pts)
    bw, bh = float(pts[0].max() - pts[0].min()), float(pts[1].max() - pts[1].min())
    CW, CH = int(np.ceil((bw + 16) / 16.0) * 16), int(np.ceil((bh + 16) / 16.0) * 16)
    C = np.array([[1.0, 0.0, (CW - bw) / 2.0 - pts[0].min()], [0.0, 1.0, (CH - bh) / 2.0 - pts[1].min()], [0.0, 0.0, 1.0]])
    return np.array([C @ M[k] for k in range(len(M))], dtype=np.float64), (CW, CH)


def fit_horizon_angle(ref_img: np.ndarray) -> tuple[float, int, int]:
    """Slope of a dark horizon band (a far shore, a tree line) on the median picture, degrees."""
    H, W = ref_img.shape[:2]
    gray = cv2.GaussianBlur(cv2.cvtColor(ref_img, cv2.COLOR_BGR2GRAY).astype(np.float64), (0, 0), 2.0)
    valid = ref_img.max(axis=-1) > 10
    y_lo, y_hi = int(H * 0.36), int(H * 0.56)
    hp = []
    for x in range(int(W * 0.22), int(W * 0.96), 8):
        if not valid[y_lo:y_hi, x].all():
            continue
        col = gray[y_lo:y_hi, max(0, x - 4): min(W, x + 5)].mean(axis=1)
        y = int(np.argmin(col)) + y_lo
        if col.max() - col.min() > 22.0:
            hp.append((x, y))
    hp = np.array(hp, dtype=np.float64)
    if len(hp) < 10:
        return 0.0, 0, len(hp)
    rng = np.random.default_rng(0)
    best_inl = None
    for _ in range(3000):
        i, j = rng.choice(len(hp), 2, replace=False)
        if abs(hp[j, 0] - hp[i, 0]) < 150:
            continue
        a = (hp[j, 1] - hp[i, 1]) / (hp[j, 0] - hp[i, 0])
        b = hp[i, 1] - a * hp[i, 0]
        inl = np.abs(hp[:, 1] - (a * hp[:, 0] + b)) < 3.5
        if best_inl is None or inl.sum() > best_inl.sum():
            best_inl = inl
    if best_inl is None or best_inl.sum() < 2:
        return 0.0, 0, len(hp)
    a, _ = np.polyfit(hp[best_inl, 0], hp[best_inl, 1], 1)
    return float(np.degrees(np.arctan(a))), int(best_inl.sum()), len(hp)


def median_picture(u8s, clean, M, canvas) -> np.ndarray:
    CW, CH = canvas
    st = np.array([cv2.warpAffine(u8s[k], M[k][:2], (CW, CH), flags=cv2.INTER_LINEAR) for k in range(len(u8s))], dtype=np.float32)
    st[~np.array([cv2.warpAffine(clean[k], M[k][:2], (CW, CH), flags=cv2.INTER_NEAREST) > 127 for k in range(len(u8s))])] = np.nan
    with np.errstate(all="ignore"):
        return np.nan_to_num(np.nanmedian(st, axis=0)).astype(np.uint8)


# ------------------------------------------------------------ stage 1: rigid pose graph

def solve_pose_graph(u8_frames, boxes, ref_k: int):
    """Dense multi-pair SIFT + exact rigid fit per pair + global Huber IRLS pose graph."""
    N = len(u8_frames)
    clahe = cv2.createCLAHE(clipLimit=3.0, tileGridSize=(8, 8))
    sift = cv2.SIFT_create(nfeatures=3000, contrastThreshold=0.015, edgeThreshold=12)
    bf = cv2.BFMatcher(cv2.NORM_L2)
    kps, dess = [], []
    for k, im in enumerate(u8_frames):
        mk = build_clean_mask(im, boxes[k], inset=22)
        kp, des = sift.detectAndCompute(clahe.apply(cv2.cvtColor(im, cv2.COLOR_BGR2GRAY)), mk)
        kps.append(kp)
        dess.append(des)

    edges = []
    for i in range(N):
        if dess[i] is None or len(dess[i]) < 15:
            continue
        for lag in (1, 2, 3, 4, 6, 8, 12, 16, 20, 24):
            j = i + lag
            if j >= N or dess[j] is None or len(dess[j]) < 15:
                continue
            matches = bf.knnMatch(dess[j], dess[i], k=2)
            good = [m for pair in matches if len(pair) == 2 for m, n in [pair] if m.distance < 0.72 * n.distance]
            if len(good) < 16:
                continue
            pj = np.float32([kps[j][m.queryIdx].pt for m in good])
            pi = np.float32([kps[i][m.trainIdx].pt for m in good])
            M_sim, inl = cv2.estimateAffinePartial2D(pj, pi, method=cv2.RANSAC, ransacReprojThreshold=1.8,
                                                     maxIters=3000, confidence=0.995)
            if M_sim is None or inl is None:
                continue
            inl_mask = inl.ravel().astype(bool)
            ninl = int(inl_mask.sum())
            if ninl < 16 or abs(float(np.hypot(M_sim[0, 0], M_sim[0, 1])) - 1.0) > 0.015:
                continue
            dth, dtx, dty = kabsch_se2(pj[inl_mask].astype(np.float64), pi[inl_mask].astype(np.float64))
            if abs(np.degrees(dth)) > 3.5:
                continue
            R_ij = np.array([[np.cos(dth), -np.sin(dth)], [np.sin(dth), np.cos(dth)]])
            med_err = float(np.median(np.linalg.norm((pj[inl_mask] @ R_ij.T) + np.array([dtx, dty]) - pi[inl_mask], axis=1)))
            if med_err > 1.35:
                continue
            if float(np.std(pi[inl_mask, 0])) < 45.0 or float(np.std(pi[inl_mask, 1])) < 25.0:
                continue
            weight = (ninl / (0.35 + med_err) ** 2) * (1.0 / (1.0 + 0.03 * lag))
            edges.append((i, j, dth, dtx, dty, weight))

    adj = [[] for _ in range(N)]
    for i, j, *_ in edges:
        adj[i].append(j)
        adj[j].append(i)
    visited = np.zeros(N, dtype=bool)
    q = [ref_k]
    visited[ref_k] = True
    while q:
        u = q.pop()
        for v in adj[u]:
            if not visited[v]:
                visited[v] = True
                q.append(v)
    conn_idx, disc_idx = np.where(visited)[0], np.where(~visited)[0]
    node_map = {int(k): idx for idx, k in enumerate(conn_idx)}
    conn_edges = [e for e in edges if visited[e[0]] and visited[e[1]]]
    nc, n_e = len(conn_idx), len(conn_edges)
    w_base = np.array([e[5] for e in conn_edges], dtype=np.float64)

    A_rot = np.zeros((n_e + 1, nc))
    b_rot = np.zeros(n_e + 1)
    for idx, (i, j, dth, *_) in enumerate(conn_edges):
        A_rot[idx, node_map[j]], A_rot[idx, node_map[i]], b_rot[idx] = 1.0, -1.0, dth
    A_rot[n_e, node_map[ref_k]] = 1.0
    w_r = np.concatenate([w_base, [1e6]])
    theta_c = np.zeros(nc)
    for _ in range(8):
        sw = np.sqrt(w_r)
        theta_c, *_ = np.linalg.lstsq(A_rot * sw[:, None], b_rot * sw, rcond=None)
        res = np.abs(A_rot[:n_e] @ theta_c - b_rot[:n_e])
        delta = np.radians(0.08)
        w_r = np.concatenate([w_base * np.where(res <= delta, 1.0, delta / np.maximum(res, 1e-12)), [1e6]])

    A_t = np.zeros((n_e + 1, nc))
    bx, by = np.zeros(n_e + 1), np.zeros(n_e + 1)
    for idx, (i, j, dth, dtx, dty, _) in enumerate(conn_edges):
        th_i = theta_c[node_map[i]]
        ci, si = np.cos(th_i), np.sin(th_i)
        A_t[idx, node_map[j]], A_t[idx, node_map[i]] = 1.0, -1.0
        bx[idx], by[idx] = ci * dtx - si * dty, si * dtx + ci * dty
    A_t[n_e, node_map[ref_k]] = 1.0
    w_t = np.concatenate([w_base, [1e6]])
    tx_c, ty_c = np.zeros(nc), np.zeros(nc)
    for _ in range(10):
        sw = np.sqrt(w_t)
        Aw = A_t * sw[:, None]
        tx_c, *_ = np.linalg.lstsq(Aw, bx * sw, rcond=None)
        ty_c, *_ = np.linalg.lstsq(Aw, by * sw, rcond=None)
        rmag = np.hypot(A_t[:n_e] @ tx_c - bx[:n_e], A_t[:n_e] @ ty_c - by[:n_e])
        w_t = np.concatenate([w_base * np.where(rmag <= 0.6, 1.0, 0.6 / np.maximum(rmag, 1e-12)), [1e6]])
    res_t = np.hypot(A_t[:n_e] @ tx_c - bx[:n_e], A_t[:n_e] @ ty_c - by[:n_e])

    theta, tx, ty = np.zeros(N), np.zeros(N), np.zeros(N)
    for k in conn_idx:
        idx = node_map[int(k)]
        theta[k], tx[k], ty[k] = theta_c[idx], tx_c[idx], ty_c[idx]
    for k in disc_idx:
        cx_conn = np.array([0.5 * (boxes[c][0] + boxes[c][2]) for c in conn_idx])
        cy_conn = np.array([0.5 * (boxes[c][1] + boxes[c][3]) for c in conn_idx])
        wx_conn = np.array([np.cos(theta[c]) * cx_conn[m] - np.sin(theta[c]) * cy_conn[m] + tx[c] for m, c in enumerate(conn_idx)])
        wy_conn = np.array([np.sin(theta[c]) * cx_conn[m] + np.cos(theta[c]) * cy_conn[m] + ty[c] for m, c in enumerate(conn_idx)])
        th_k = float(np.interp(k, conn_idx, theta[conn_idx]))
        wx_k, wy_k = float(np.interp(k, conn_idx, wx_conn)), float(np.interp(k, conn_idx, wy_conn))
        cx_k, cy_k = 0.5 * (boxes[k][0] + boxes[k][2]), 0.5 * (boxes[k][1] + boxes[k][3])
        theta[k] = th_k
        tx[k] = wx_k - (np.cos(th_k) * cx_k - np.sin(th_k) * cy_k)
        ty[k] = wy_k - (np.sin(th_k) * cx_k + np.cos(th_k) * cy_k)
    M = np.array([se2_mat(theta[k], tx[k], ty[k]) for k in range(N)], dtype=np.float64)
    stats = {"n_edges": n_e, "connected_frames": int(nc), "attached_frames": [int(x) for x in disc_idx],
             "trans_res_med_px": round(float(np.median(res_t)), 4) if n_e else None}
    print(f"[1] pose graph: {n_e} pairs, {nc}/{N} linked, attach {stats['attached_frames']}", flush=True)
    return M, stats, set(int(x) for x in disc_idx)


def refine_euclidean_ecc(u8_frames, boxes, M_init, disc_set, template_from: int):
    """Three passes of rigid ECC against the median of the shot; frames SIFT could not link are
    first placed by band-pass correlation. `template_from`: the template prefers frames from here
    on and fills from earlier ones, to keep a destroyed stretch at the head out of it."""
    N = len(u8_frames)
    pts = []
    for k, (x0, y0, x1, y1) in enumerate(boxes):
        cor = np.array([[x0, y0, 1], [x1, y0, 1], [x0, y1, 1], [x1, y1, 1]], dtype=np.float64).T
        pts.append((M_init[k] @ cor)[:2])
    pts = np.hstack(pts)
    pad = 24
    O = np.array([[1.0, 0.0, -pts[0].min() + pad], [0.0, 1.0, -pts[1].min() + pad], [0.0, 0.0, 1.0]])
    W0 = int(np.ceil(pts[0].max() - pts[0].min() + 2 * pad))
    H0 = int(np.ceil(pts[1].max() - pts[1].min() + 2 * pad))
    M = np.array([O @ M_init[k] for k in range(N)], dtype=np.float64)
    clahe = cv2.createCLAHE(clipLimit=3.0, tileGridSize=(8, 8))
    dog = lambda im: prep_dog(im, clahe)
    clean = [build_clean_mask(u8_frames[k], boxes[k], inset=18) for k in range(N)]
    crit = (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 70, 1e-5)
    ref_img = None
    for it in range(3):
        warped = [cv2.warpAffine(u8_frames[k], M[k][:2], (W0, H0), flags=cv2.INTER_LINEAR) for k in range(N)]
        wmask = [cv2.warpAffine(clean[k], M[k][:2], (W0, H0), flags=cv2.INTER_NEAREST) > 127 for k in range(N)]

        def nanmed(sel):
            st = np.array([warped[k] for k in sel], dtype=np.float32)
            st[~np.array([wmask[k] for k in sel])] = np.nan
            with np.errstate(all="ignore"):
                med = np.nanmedian(st, axis=0)
                return med, np.nanmedian(np.abs(st - med[None, ...]), axis=0)

        sel_c = [k for k in range(template_from, N) if (it > 0 or k not in disc_set)]
        sel_e = [k for k in range(0, template_from) if (it > 0 or k not in disc_set)]
        med_c, mad_c = nanmed(sel_c)
        if sel_e:
            med_e, mad_e = nanmed(sel_e)
            ref_f, mad_f = np.where(np.isnan(med_c), med_e, med_c), np.where(np.isnan(mad_c), mad_e, mad_c)
        else:
            ref_f, mad_f = med_c, mad_c
        ref_valid = ~np.isnan(ref_f).any(axis=-1)
        ref_img = np.nan_to_num(ref_f).astype(np.uint8)
        static_ok = ref_valid & (np.nan_to_num(mad_f, nan=99.0).mean(axis=-1) < 14.0)
        G_ref = dog(ref_img)
        accepted = 0
        for k in range(N):
            is_disc = (k in disc_set) and it == 0
            if is_disc:
                mk0 = cv2.erode((wmask[k] & ref_valid).astype(np.uint8) * 255, np.ones((7, 7), np.uint8))
                G_cur0 = dog(warped[k])
                ys_m, xs_m = np.where(mk0 > 0)
                if len(xs_m) > 500:
                    x0m, x1m = max(0, int(xs_m.min())), min(W0, int(xs_m.max()))
                    y0m, y1m = max(0, int(ys_m.min())), min(H0, int(ys_m.max()))
                    g_r2 = cv2.resize(G_ref, None, fx=0.5, fy=0.5, interpolation=cv2.INTER_AREA)
                    g_c2 = cv2.resize(G_cur0, None, fx=0.5, fy=0.5, interpolation=cv2.INTER_AREA)
                    m_2 = cv2.resize(mk0, (g_r2.shape[1], g_r2.shape[0]), interpolation=cv2.INTER_NEAREST)
                    pad_s = 28
                    tx0, tx1 = max(pad_s, x0m // 2), min(g_r2.shape[1] - pad_s, x1m // 2)
                    ty0, ty1 = max(pad_s, y0m // 2), min(g_r2.shape[0] - pad_s, y1m // 2)
                    if tx1 - tx0 > 40 and ty1 - ty0 > 40:
                        res_tm = cv2.matchTemplate(g_r2[ty0 - pad_s: ty1 + pad_s, tx0 - pad_s: tx1 + pad_s],
                                                   g_c2[ty0:ty1, tx0:tx1], cv2.TM_CCOEFF_NORMED,
                                                   mask=(m_2[ty0:ty1, tx0:tx1] > 0).astype(np.float32))
                        _, max_v, _, max_loc = cv2.minMaxLoc(res_tm)
                        if max_v > 0.25:
                            dx0, dy0 = float(max_loc[0] - pad_s) * 2.0, float(max_loc[1] - pad_s) * 2.0
                            M[k] = np.array([[1.0, 0.0, dx0], [0.0, 1.0, dy0], [0.0, 0.0, 1.0]]) @ M[k]
                            warped[k] = cv2.warpAffine(u8_frames[k], M[k][:2], (W0, H0), flags=cv2.INTER_LINEAR)
                            wmask[k] = cv2.warpAffine(clean[k], M[k][:2], (W0, H0), flags=cv2.INTER_NEAREST) > 127
            mk = cv2.erode((wmask[k] & static_ok).astype(np.uint8) * 255, np.ones((7, 7), np.uint8))
            if (mk > 0).sum() < 8000:
                mk = cv2.erode((wmask[k] & ref_valid).astype(np.uint8) * 255, np.ones((7, 7), np.uint8))
            G_cur = dog(warped[k])
            Wt = np.eye(2, 3, dtype=np.float32)
            cc = -1.0
            max_sh, max_rot, min_cc = (10.0, 1.2, 0.22) if is_disc else (6.0, 0.7, 0.28)
            try:
                prev_sc = None
                for sc in (0.5, 1.0):
                    if sc < 1.0:
                        a = cv2.resize(G_ref, None, fx=sc, fy=sc, interpolation=cv2.INTER_AREA)
                        b = cv2.resize(G_cur, None, fx=sc, fy=sc, interpolation=cv2.INTER_AREA)
                        mm = cv2.resize(mk, (a.shape[1], a.shape[0]), interpolation=cv2.INTER_NEAREST)
                    else:
                        a, b, mm = G_ref, G_cur, mk
                    if prev_sc is not None:
                        Wt[:, 2] *= (sc / prev_sc)
                    cc, Wt = cv2.findTransformECC(a, b, Wt, cv2.MOTION_EUCLIDEAN, crit, mm, 3)
                    prev_sc = sc
            except cv2.error:
                pass
            Ci = np.vstack([cv2.invertAffineTransform(Wt), [0.0, 0.0, 1.0]]).astype(np.float64)
            dth = float(np.arctan2(Ci[1, 0], Ci[0, 0]))
            c_pt = np.array([W0 / 2.0, H0 / 2.0, 1.0])
            sh = float(np.hypot(*((Ci @ c_pt)[:2] - c_pt[:2])))
            if cc > min_cc and sh < max_sh and abs(np.degrees(dth)) < max_rot:
                M[k] = rigid(Ci @ M[k])
                accepted += 1
        print(f"[1] ECC pass {it}: {accepted}/{N} accepted", flush=True)
    return M, ref_img, (W0, H0)


def stage1(u8s, boxes, ref_k, template_from, level):
    M_graph, stats, disc = solve_pose_graph(u8s, boxes, ref_k)
    M, ref_img, (W0, H0) = refine_euclidean_ecc(u8s, boxes, M_graph, disc, template_from)
    ang = 0.0
    if level:
        ang, inl, tot = fit_horizon_angle(ref_img)
        print(f"[1] horizon {ang:+.3f} deg ({inl}/{tot})", flush=True)
    Lr = np.vstack([cv2.getRotationMatrix2D((W0 / 2.0, H0 / 2.0), ang, 1.0), [0.0, 0.0, 1.0]])
    M = np.array([rigid(Lr @ M[k]) for k in range(len(M))], dtype=np.float64)
    M, canvas = recentre(M, boxes)
    stats["horizon_deg"] = round(ang, 4)
    return M, canvas, stats


# ------------------------------------------------------------ pairwise polish (stage 2, and stage 3 pass A)

def pairwise_polish(u8s, clean, M, canvas, dog_mask: bool, passes: int = 2):
    """Pairwise rigid ECC between frames 1-8 apart on the static scene, solved for all frames.
    dog_mask False: stage 2 (pixel MAD static mask); True: stage 3 pass A (DoG MAD)."""
    N = len(u8s)
    CW, CH = canvas
    clahe = cv2.createCLAHE(3.0, (8, 8))
    crit = (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 50 if dog_mask else 55, 1e-5)
    cx_c, cy_c = CW / 2.0, CH / 2.0
    min_h, min_f, full_lag, min_cc, prior = (2000, 6000, 2, 0.28, 0.01) if dog_mask else (1500, 5000, 3, 0.30, 0.015)
    huber_t = 0.30 if dog_mask else 0.35
    log = []
    for it in range(passes):
        w_u8 = [cv2.warpAffine(u8s[k], M[k][:2], (CW, CH), flags=cv2.INTER_LINEAR) for k in range(N)]
        w_mk = [cv2.warpAffine(clean[k], M[k][:2], (CW, CH), flags=cv2.INTER_NEAREST) > 127 for k in range(N)]
        dogs = [prep_dog(im, clahe) for im in w_u8]
        if dog_mask:
            static_ok, _ = dog_static_mask(dogs, w_mk)
        else:
            st = np.array(w_u8, dtype=np.float32)
            st[~np.array(w_mk)] = np.nan
            with np.errstate(all="ignore"):
                med = np.nanmedian(st, axis=0)
                mad = np.nanmedian(np.abs(st - med[None, ...]), axis=0)
            static_ok = (~np.isnan(med).any(axis=-1)) & (np.nan_to_num(mad, nan=99.0).mean(axis=-1) < 15.0)
        dogs_h = [cv2.resize(d, None, fx=0.5, fy=0.5, interpolation=cv2.INTER_AREA) for d in dogs]
        mks_full, mks_h = [], []
        for k in range(N):
            m = cv2.erode((w_mk[k] & static_ok).astype(np.uint8) * 255, np.ones((7, 7), np.uint8))
            if not dog_mask and (m > 0).sum() < 6000:
                m = cv2.erode(w_mk[k].astype(np.uint8) * 255, np.ones((7, 7), np.uint8))
            mks_full.append(m)
            mks_h.append(cv2.resize(m, (dogs_h[0].shape[1], dogs_h[0].shape[0]), interpolation=cv2.INTER_NEAREST))
        edges = []
        for i in range(N):
            for lag in (1, 2, 3, 5, 8):
                j = i + lag
                if j >= N:
                    continue
                mk_h = mks_h[i] & mks_h[j]
                if (mk_h > 0).sum() < min_h:
                    continue
                Wt = np.eye(2, 3, dtype=np.float32)
                try:
                    cc_h, Wt = cv2.findTransformECC(dogs_h[i], dogs_h[j], Wt, cv2.MOTION_EUCLIDEAN, crit, mk_h, 3)
                    if cc_h < 0.25:
                        continue
                    Wt[:, 2] *= 2.0
                    cc = cc_h
                    if lag <= full_lag:
                        mk_f = mks_full[i] & mks_full[j]
                        if (mk_f > 0).sum() >= min_f:
                            cc, Wt = cv2.findTransformECC(dogs[i], dogs[j], Wt, cv2.MOTION_EUCLIDEAN, crit, mk_f, 3)
                except cv2.error:
                    continue
                if cc < min_cc:
                    continue
                Ci = cv2.invertAffineTransform(Wt)
                dth = float(np.arctan2(Ci[1, 0], Ci[0, 0]))
                dtx = float(Ci[0, 0] * cx_c + Ci[0, 1] * cy_c + Ci[0, 2] - cx_c)
                dty = float(Ci[1, 0] * cx_c + Ci[1, 1] * cy_c + Ci[1, 2] - cy_c)
                if np.hypot(dtx, dty) > 12.0 or abs(np.degrees(dth)) > 1.5:
                    continue
                edges.append((i, j, dth, dtx, dty, (cc ** 2) / (1.0 + 0.15 * (lag - 1))))
        n_e = len(edges)
        if n_e == 0:
            break
        A = np.zeros((n_e + N, N))
        b_th, b_x, b_y, w_base = np.zeros(n_e + N), np.zeros(n_e + N), np.zeros(n_e + N), np.zeros(n_e + N)
        for idx, (i, j, dth, dtx, dty, w) in enumerate(edges):
            A[idx, j], A[idx, i] = 1.0, -1.0
            b_th[idx], b_x[idx], b_y[idx], w_base[idx] = dth, dtx, dty, w
        for k in range(N):
            A[n_e + k, k], w_base[n_e + k] = 1.0, prior
        wr = w_base.copy()
        u_th = np.zeros(N)
        for _ in range(8):
            sw = np.sqrt(wr)
            u_th, *_ = np.linalg.lstsq(A * sw[:, None], b_th * sw, rcond=None)
            res = np.abs(A[:n_e] @ u_th - b_th[:n_e])
            delta = np.radians(0.05)
            wr[:n_e] = w_base[:n_e] * np.where(res <= delta, 1.0, delta / np.maximum(res, 1e-12))
        wt = w_base.copy()
        u_x, u_y = np.zeros(N), np.zeros(N)
        for _ in range(10):
            sw = np.sqrt(wt)
            Aw = A * sw[:, None]
            u_x, *_ = np.linalg.lstsq(Aw, b_x * sw, rcond=None)
            u_y, *_ = np.linalg.lstsq(Aw, b_y * sw, rcond=None)
            rmag = np.hypot(A[:n_e] @ u_x - b_x[:n_e], A[:n_e] @ u_y - b_y[:n_e])
            wt[:n_e] = w_base[:n_e] * np.where(rmag <= huber_t, 1.0, huber_t / np.maximum(rmag, 1e-12))
        T0 = np.array([[1.0, 0.0, -cx_c], [0.0, 1.0, -cy_c], [0.0, 0.0, 1.0]])
        for k in range(N):
            T1 = np.array([[1.0, 0.0, cx_c + u_x[k]], [0.0, 1.0, cy_c + u_y[k]], [0.0, 0.0, 1.0]])
            M[k] = rigid((T1 @ se2_mat(u_th[k], 0.0, 0.0) @ T0) @ M[k])
        sh = np.hypot(u_x, u_y)
        print(f"[{'3a' if dog_mask else '2'}] polish pass {it}: {n_e} pairs, update med {np.median(sh):.3f} px max {sh.max():.3f} px", flush=True)
        log.append({"pass": it, "n_edges": n_e, "update_med_px": round(float(np.median(sh)), 4), "update_max_px": round(float(sh.max()), 4)})
    return M, log


def relevel(u8s, clean, M, canvas, keep_rigid: bool):
    """Once a stage is done, re-measure the horizon on the median picture and correct what is left."""
    CW, CH = canvas
    ang, inl, tot = fit_horizon_angle(median_picture(u8s, clean, M, canvas))
    if abs(ang) > 0.05 and inl >= 20:
        Lr = np.vstack([cv2.getRotationMatrix2D((CW / 2.0, CH / 2.0), ang, 1.0), [0.0, 0.0, 1.0]])
        M = np.array([rigid(Lr @ M[k]) if keep_rigid else Lr @ M[k] for k in range(len(M))], dtype=np.float64)
    return M, round(ang, 4)


# ------------------------------------------------------------ stage 3: film-curl unwarp

def dog_static_mask(dogs, w_mk):
    """Static scene in band-pass pictures (immune to colour stains), and their median."""
    st = np.array(dogs, dtype=np.float32)
    st[~np.array(w_mk)] = np.nan
    with np.errstate(all="ignore"):
        med = np.nanmedian(st, axis=0)
        mad = np.nanmedian(np.abs(st - med[None, ...]), axis=0)
    valid = ~np.isnan(med)
    H = med.shape[0]
    mad_clean = np.nan_to_num(mad, nan=1.0)
    static_ok = valid & (mad_clean < 0.22)
    static_ok[: int(H * 0.54), :] |= (valid[: int(H * 0.54), :] & (mad_clean[: int(H * 0.54), :] < 0.30))
    static_ok[int(H * 0.80):, :] |= (valid[int(H * 0.80):, :] & (mad_clean[int(H * 0.80):, :] < 0.30))
    return static_ok, np.nan_to_num(med).astype(np.float32)


def polar_rotation(A2: np.ndarray) -> np.ndarray:
    U, _, Vt = np.linalg.svd(A2)
    R = U @ Vt
    if np.linalg.det(R) < 0:
        U[:, -1] *= -1
        R = U @ Vt
    return R


def curl_unwarp(u8s, clean, M, canvas, passes: int = 2):
    """Per frame, an affine fit to the static scene, kept only when clearly better than rigid and
    within physical strain bounds; then the mean strain is removed (size and aspect stay 1)."""
    N = len(u8s)
    CW, CH = canvas
    clahe = cv2.createCLAHE(3.0, (8, 8))
    crit = (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 80, 1e-6)
    cx_c, cy_c = CW / 2.0, CH / 2.0
    c_pt = np.array([cx_c, cy_c, 1.0])
    log = []
    for it in range(passes):
        w_u8 = [cv2.warpAffine(u8s[k], M[k][:2], (CW, CH), flags=cv2.INTER_LINEAR) for k in range(N)]
        w_mk = [cv2.warpAffine(clean[k], M[k][:2], (CW, CH), flags=cv2.INTER_NEAREST) > 127 for k in range(N)]
        dogs = [prep_dog(im, clahe) for im in w_u8]
        static_ok, ref_dog = dog_static_mask(dogs, w_mk)
        n_aff = n_euc = n_keep = 0
        strains = []
        for k in range(N):
            mk = cv2.erode((w_mk[k] & static_ok).astype(np.uint8) * 255, np.ones((7, 7), np.uint8))
            if (mk > 0).sum() < 8000:
                n_keep += 1
                continue
            We = np.eye(2, 3, dtype=np.float32)
            cc_e = -1.0
            try:
                cc_e, We = cv2.findTransformECC(ref_dog, dogs[k], We, cv2.MOTION_EUCLIDEAN, crit, mk, 3)
            except cv2.error:
                pass
            Wa = We.copy()
            cc_a = -1.0
            try:
                cc_a, Wa = cv2.findTransformECC(ref_dog, dogs[k], Wa, cv2.MOTION_AFFINE, crit, mk, 3)
            except cv2.error:
                pass
            Ci_e = np.vstack([cv2.invertAffineTransform(We), [0.0, 0.0, 1.0]]).astype(np.float64)
            Ci_a = np.vstack([cv2.invertAffineTransform(Wa), [0.0, 0.0, 1.0]]).astype(np.float64)
            sh_e = float(np.hypot(*((Ci_e @ c_pt)[:2] - c_pt[:2])))
            sh_a = float(np.hypot(*((Ci_a @ c_pt)[:2] - c_pt[:2])))
            lin_dev = float(np.abs(polar_rotation(Ci_a[:2, :2]).T @ Ci_a[:2, :2] - np.eye(2)).max())
            M_cand = Ci_a @ M[k]
            tot_strain = float(np.abs(polar_rotation(M_cand[:2, :2]).T @ M_cand[:2, :2] - np.eye(2)).max())
            if cc_a > 0.32 and cc_a >= cc_e + 0.012 and sh_a < 8.0 and lin_dev < 0.032 and tot_strain < 0.038:
                M[k] = M_cand
                n_aff += 1
                strains.append(tot_strain * 100.0)
            elif cc_e > 0.30 and sh_e < 8.0:
                M[k] = Ci_e @ M[k]
                n_euc += 1
            else:
                n_keep += 1
        mean_strain = np.mean([polar_rotation(M[k][:2, :2]).T @ M[k][:2, :2] for k in range(N)], axis=0)
        T0 = np.array([[1.0, 0.0, -cx_c], [0.0, 1.0, -cy_c], [0.0, 0.0, 1.0]])
        T1 = np.array([[1.0, 0.0, cx_c], [0.0, 1.0, cy_c], [0.0, 0.0, 1.0]])
        G = T1 @ np.vstack([np.hstack([np.linalg.inv(mean_strain), [[0.0], [0.0]]]), [0.0, 0.0, 1.0]]) @ T0
        M = np.array([G @ M[k] for k in range(N)], dtype=np.float64)
        print(f"[3b] unwarp pass {it}: affine {n_aff}, rigid {n_euc}, kept {n_keep}, "
              f"strain med {np.median(strains) if strains else 0:.2f}% max {max(strains) if strains else 0:.2f}%", flush=True)
        log.append({"pass": it, "affine": n_aff, "rigid": n_euc, "kept": n_keep,
                    "strain_med_pct": round(float(np.median(strains)), 3) if strains else 0.0,
                    "strain_max_pct": round(float(max(strains)), 3) if strains else 0.0})
    return M, log


# ------------------------------------------------------------ FilmGate output

def source_number(name: str) -> int:
    digits = re.findall(r"(\d+)\D*$", Path(name).name)
    return int(digits[0]) if digits else -1


def output_maps(M, boxes, ref_k, mode, sigma_x, sigma_y, sigma_rot):
    """Maps from each source frame to an output frame of the source's size.
    'locked': the still scene, placed so the reference frame's picture stays where it is on the
    source (its levelling kept).
    'follow': each frame stays where and how it sits on the source, on average: the locked map's
    shift and rotation (about the anchor picture's centre) are smoothed over time and that smooth
    part is given back, so only their fast part (shake, wobble) and the warp are taken out. The
    camera move, the frame's position and its tilt are the source's.
    Returns the maps and, per frame, the part given back (shift x, y in px, rotation in degrees)."""
    x0, y0, x1, y1 = boxes[ref_k]
    c_ref = np.array([0.5 * (x0 + x1), 0.5 * (y0 + y1)])
    off = c_ref - (M[ref_k] @ np.array([*c_ref, 1.0]))[:2]
    C = np.array([[1.0, 0.0, off[0]], [0.0, 1.0, off[1]], [0.0, 0.0, 1.0]])
    F = np.array([C @ M[k] for k in range(len(M))], dtype=np.float64)
    kept = np.zeros((len(F), 3))
    if mode == "follow":
        shift = np.array([(f @ np.array([*c_ref, 1.0]))[:2] - c_ref for f in F])
        theta = np.unwrap(np.array([np.arctan2(R[1, 0], R[0, 0]) for R in (polar_rotation(f[:2, :2]) for f in F)]))
        kept[:, 0] = gaussian_smooth_1d(shift[:, 0], sigma=sigma_x)
        kept[:, 1] = gaussian_smooth_1d(shift[:, 1], sigma=sigma_y)
        kept[:, 2] = gaussian_smooth_1d(theta, sigma=sigma_rot)
        G = []
        for k in range(len(F)):
            c, s_ = np.cos(kept[k, 2]), np.sin(kept[k, 2])
            R = np.array([[c, -s_], [s_, c]])
            P = np.eye(3)
            P[:2, :2] = R
            P[:2, 2] = c_ref - R @ c_ref + kept[k, :2]  # rotate about the anchor's centre, then shift
            G.append(np.linalg.inv(P) @ F[k])
        F = np.array(G, dtype=np.float64)
        kept[:, 2] = np.degrees(kept[:, 2])
    return F, kept


def removed_motion(F, size):
    """Per frame, what the map takes out of the source frame, about the frame's centre: the shift,
    the rotation and the non-rigid part (warp strain, % of the size)."""
    W, H = size
    c = np.array([0.5 * (W - 1), 0.5 * (H - 1), 1.0])
    rows = []
    for k, f in enumerate(F):
        d = (f @ c)[:2] - c[:2]
        A = f[:2, :2]
        Rm = polar_rotation(A)
        rows.append({"frame": k, "shift_x_px": round(float(d[0]), 3), "shift_y_px": round(float(d[1]), 3),
                     "rotation_deg": round(float(np.degrees(np.arctan2(Rm[1, 0], Rm[0, 0]))), 4),
                     "warp_pct": round(float(100 * np.abs(Rm.T @ A - np.eye(2)).max()), 4)})
    return rows


def export_ofx(path: Path, F, names, size, box, note: str) -> None:
    """FilmGate Stabilizer tracking file, version 4: per frame the output-to-source affine map
    about the image centre, source = A (out - pivot) + pivot - (dx, dy). Replay with Use Frame Numbers.
    F maps each input frame to its output; the restore file passes the inverse maps."""
    W, H = size
    px, py = 0.5 * (W - 1), 0.5 * (H - 1)
    gx0, gy0 = int(np.clip(np.floor(box[0]), 0, W - 2)), int(np.clip(np.floor(box[1]), 0, H - 2))
    gx1, gy1 = int(np.clip(np.ceil(box[2]), gx0 + 1, W)), int(np.clip(np.ceil(box[3]), gy0 + 1, H))
    numbers = [source_number(n) for n in names]
    # Use Frame Numbers matches the first column: the file's own number when every file has one.
    usable = all(n >= 0 for n in numbers) and len(set(numbers)) == len(numbers)
    lines = ["film-gate-stabilizer-ofx 4",
             f"# written by scenelock.py: {note}",
             f"size {W} {H}", "border_tone dark", f"gate {gx0} {gy0} {gx1} {gy1}",
             f"centers {gx0:.6f} {gx1:.6f} {gy0:.6f} {gy1:.6f}", "probe_radius 24", f"frames {len(F)}",
             f"pivot {px:.12g} {py:.12g}",
             "# frame source_number dx dy valid probe_left probe_right probe_top probe_bottom a11 a12 a21 a22"]
    for k in range(len(F)):
        inv = np.linalg.inv(F[k])
        B, t = inv[:2, :2], inv[:2, 2]
        d = np.array([px, py]) - B @ np.array([px, py]) - t
        lines.append(" ".join([str(numbers[k] if usable else k), str(numbers[k]), f"{d[0]:.9f}", f"{d[1]:.9f}", "1",
                               "nan", "nan", "nan", "nan"] + [f"{v:.12g}" for v in B.ravel()]))
    path.write_text("\n".join(lines) + "\n")


def main() -> None:
    ap = argparse.ArgumentParser(description="FilmGate SceneLock: stabilise a shot on the picture and write a FilmGate "
                                             "Stabilizer tracking file (see the module docstring).")
    ap.add_argument("--input-dir", required=True, help="Directory of source frames (16-bit or 8-bit PNG/TIFF).")
    ap.add_argument("--glob", default="*.png", help="File pattern (default *.png).")
    ap.add_argument("--output", required=True, help="Tracking file to write (FilmGateStabilizer.ofx.txt).")
    ap.add_argument("--report", default=None, help="Optional JSON report: statistics and the maps.")
    ap.add_argument("--restore", default=None,
                    help="Restore tracking file to write, the inverse (default: next to --output, .restore before .ofx.txt).")
    ap.add_argument("--mode", choices=["follow", "locked"], default="follow",
                    help="follow: keep the camera move, smoothed (default). locked: hold the scene still.")
    ap.add_argument("--sigma-x", type=float, default=10.0, help="Camera move smoothing, frames (follow, horizontal).")
    ap.add_argument("--sigma-y", type=float, default=14.0, help="Camera move smoothing, frames (follow, vertical).")
    ap.add_argument("--sigma-rotation", type=float, default=14.0, help="Tilt smoothing, frames (follow).")
    ap.add_argument("--ref-frame", type=int, default=None, help="0-based anchor frame, a clean one (default: the middle).")
    ap.add_argument("--no-curl-unwarp", action="store_true", help="Rigid only: skip stage 3's affine unwarp.")
    ap.add_argument("--level-horizon", action="store_true", help="Level a horizon (a far shore or tree line); locked mode only.")
    ap.add_argument("--template-from", type=int, default=0,
                    help="Stage 1's median picture prefers frames from this one on. Default 0: all frames.")
    g = ap.add_argument_group("picture area (masks only)")
    g.add_argument("--aperture-mode", choices=["full", "filmstrip", "box"], default="full",
                   help="full: the picture fills the frame. filmstrip: overscan with frame lines and perforations. box: a fixed rectangle.")
    g.add_argument("--aperture-box", default=None, help="x0,y0,x1,y1 (box).")
    g.add_argument("--pitch", type=int, default=567, help="Frame pitch, px (filmstrip).")
    g.add_argument("--aperture-w", type=int, default=None, help="Picture width, px.")
    g.add_argument("--aperture-h", type=int, default=None, help="Picture height, px.")
    g.add_argument("--line-columns", default=None, help="x0,x1: columns where the frame lines are read (filmstrip).")
    g.add_argument("--top-line-search", default=None, help="y0,y1: rows searched for the upper frame line (filmstrip).")
    g.add_argument("--left-side-search", default=None, help="x0,x1: columns searched for the picture's left side.")
    g.add_argument("--right-side-search", default=None, help="x0,x1: columns searched for the picture's right side.")
    g.add_argument("--side-width", default=None, help="w0,w1: plausible distance between the two sides.")
    args = ap.parse_args()

    frames, names = load_frames(args.input_dir, args.glob)
    N = len(frames)
    H, W = frames[0].shape[:2]
    u8s = [to_u8(f) for f in frames]
    del frames
    ref_k = args.ref_frame if args.ref_frame is not None else N // 2
    print(f"{N} frames {W}x{H}, anchor {ref_k}", flush=True)
    boxes = Geometry(args, W, H).boxes(u8s)

    M, canvas, s1 = stage1(u8s, boxes, ref_k, args.template_from, args.level_horizon)
    clean = [build_clean_mask(u8s[k], boxes[k], inset=18) for k in range(N)]
    M, s2 = pairwise_polish(u8s, clean, M, canvas, dog_mask=False)
    h2 = 0.0
    if args.level_horizon:
        M, h2 = relevel(u8s, clean, M, canvas, keep_rigid=True)
    M, canvas = recentre(M, boxes)
    M, s3a = pairwise_polish(u8s, clean, M, canvas, dog_mask=True)
    s3b = []
    if not args.no_curl_unwarp:
        M, s3b = curl_unwarp(u8s, clean, M, canvas)
    h3 = 0.0
    if args.level_horizon:
        M, h3 = relevel(u8s, clean, M, canvas, keep_rigid=False)
    M, canvas = recentre(M, boxes)

    F, kept = output_maps(M, boxes, ref_k, args.mode, args.sigma_x, args.sigma_y, args.sigma_rotation)
    out = Path(args.output)
    if args.restore:
        restore = Path(args.restore)
    else:
        stem = out.name[:-len(".ofx.txt")] if out.name.endswith(".ofx.txt") else out.stem
        restore = out.with_name(stem + ".restore.ofx.txt")
    if restore.resolve() == out.resolve():
        raise SystemExit("--restore must differ from --output")
    export_ofx(out, F, names, (W, H), boxes[ref_k],
               f"SceneLock ({args.mode}), stabilised on the picture (not the frame edges)")
    export_ofx(restore, np.array([np.linalg.inv(f) for f in F]), names, (W, H), boxes[ref_k],
               f"SceneLock restore: apply to the frames stabilised with {out.name} to put back their original movement")
    removed = removed_motion(F, (W, H))
    print(f"Wrote {out} and {restore} ({N} frames, {args.mode})", flush=True)
    if args.report:
        Path(args.report).write_text(json.dumps({
            "schema": "filmgate.scenelock.v2", "frames": N, "source_size": [W, H], "reference_frame": ref_k,
            "mode": args.mode, "settings": vars(args), "boxes": [list(map(float, b)) for b in boxes],
            "stage1": s1, "stage2_polish": s2, "horizon_after_stage2_deg": h2, "stage3_polish": s3a,
            "stage3_unwarp": s3b, "horizon_after_stage3_deg": h3, "canvas": list(canvas),
            "source_to_canvas": [M[k][:2].tolist() for k in range(N)],
            "source_to_output": [F[k][:2].tolist() for k in range(N)],
            "restore_tracking": str(restore),
            "given_back_x_y_px_rotation_deg": kept.round(4).tolist(),
            "removed": removed,
        }, indent=1) + "\n")


if __name__ == "__main__":
    main()
