"""물체 모드: 학습한 메시를 사진에 맞춰 다듬는다 (그래픽카드, 2026-12-30).

fit   1. 찍은 자리와 모양을 번갈아 고친다. 메시의 깊이로 사진끼리 겹쳐 남은 어긋남을 재서 자리를 고치고(묶음 조정),
         꼭짓점을 법선 방향으로 옮겨 보며 여러 사진이 가장 잘 겹치는 자리를 찾는다.
      2. AI 법선(MoGe-2)의 결을 입힌다. 무늬가 없는 곳(흰 머리카락, 피부)은 사진만으로 자리를 잴 수 없고, AI 법선은 자리를
         모르지만 기울기는 또렷하다. 그래서 "사진으로 잰 자리는 믿는 만큼 붙들고, 그 사이의 기울기는 법선을 따른다"를 함께 푼다.
      3. 사진에서 물체로 똑똑히 보인 표면만 점으로 남긴다. 앱이 이 점들을 이어 닫은 메시로 만든다(포아송).
skin  이어 닫은 메시에서 아무 사진도 못 본 곳(놓인 바닥 쪽)을 팽팽한 막으로 펴고, 결을 한 번 더 입힌다.
      끝으로 사진마다 다른 노출을 서로 맞춘 사진을 새로 쓴다 (텍스처를 뜰 사진).

길이의 단위는 찍은 거리다 (물체 모드의 좌표: 물체 가운데 = 원점, 찍은 거리 = 1).

사용: python -I object_refine.py <요청.json>
요청: {"step": "fit" | "skin",
       "views": "<02_views>", "masks": "<03_masks_full>",   # 255 = 물체, 0 = 모름(앞에 다른 것), 그 밖 = 비어 있는 곳
       "sparse": "<04_sfm/sparse/0>",
       "normals": "<dataset/normals>", "cropMasks": "<dataset/masks>", "cropSparse": "<dataset/sparse/0>",
       "mesh": "<들어오는 메시.ply>", "out": "<나갈 메시.ply>",
       "points": "<표면의 점.ply>", "cameras": "<고친 자리.json>",   # fit은 쓰고 skin은 읽는다
       "photos": "<밝기를 맞춘 사진을 쓸 폴더>"}
출력: 위의 파일들, 마지막 줄에 결과 JSON
진행 표시: "N/M 하는 일" 줄
"""
import json
import os
import sys
import time
from concurrent.futures import ThreadPoolExecutor

import cv2
import numpy as np
import torch
import torch.nn.functional as F

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from colmap_cams import quat_to_R, read_cameras  # noqa: E402
from da3_depth import read_images_obs, read_points  # noqa: E402

D = "cuda"
torch.set_grad_enabled(False)

LOW = 0.017     # 이보다 넓은 굴곡은 사진으로 맞춘 모양을, 좁은 결은 AI 법선을 따른다
FREE = 0.018    # 사진으로 못 잰 곳을 법선이 움직일 수 있는 넓이
HELD = 0.0031   # 사진으로 또렷이 잰 곳에서의 넓이
FINE = 0.0013   # 결을 입힐 메시의 변 길이
TURN = (0.4, 0.65)  # 법선의 평균이 이보다 짧아지면 너무 넓게 본 것이다 (가는 가닥)


def f32(a):
    return a.float() if torch.is_tensor(a) else torch.as_tensor(np.asarray(a), dtype=torch.float32, device=D)


def imread(path, flag):
    image = cv2.imdecode(np.fromfile(path, np.uint8), flag)  # cv2.imread는 한글 경로를 못 연다
    if image is None:
        raise SystemExit(f"그림을 읽을 수 없음: {path}")
    return image


# ---------- 파일 ----------
TYPES = {"float": "<f4", "float32": "<f4", "double": "<f8", "uchar": "u1", "uint8": "u1", "int": "<i4", "int32": "<i4", "uint": "<u4", "uint32": "<u4"}


def read_ply(path):
    """→ 꼭짓점 (N,3), 면 (M,3), 이름 → 값 (이진 PLY)"""
    data = open(path, "rb").read()
    end = data.index(b"end_header") + 10
    end += 2 if data[end:end + 1] == b"\r" else 1
    parts, now = [], None
    for line in data[:end].decode().replace("\r", "").split("\n"):
        w = line.split()
        if w[:1] == ["element"]:
            now = [w[1], int(w[2]), []]
            parts.append(now)
        elif w[:1] == ["property"]:
            now[2] += [("n", TYPES[w[2]]), ("i", TYPES[w[3]], 3)] if w[1] == "list" else [(w[-1], TYPES[w[1]])]
    got = {}
    for name, count, fields in parts:
        got[name] = np.frombuffer(data, np.dtype(fields), count, end)
        end += got[name].nbytes
    v = got["vertex"]
    faces = got["face"]["i"].astype(np.int64) if "face" in got else np.zeros((0, 3), np.int64)
    return np.stack([v["x"], v["y"], v["z"]], -1).astype(np.float32), faces, v


def write_ply(path, v, f=None, rgb=None, normal=None):
    fields = [(k, "<f4") for k in "xyz"] + ([("nx", "<f4"), ("ny", "<f4"), ("nz", "<f4")] if normal is not None else [])
    fields += [("red", "u1"), ("green", "u1"), ("blue", "u1")] if rgb is not None else []
    a = np.empty(len(v), fields)
    for k, col in zip(("x", "y", "z", "nx", "ny", "nz"), list(v.T) + (list(normal.T) if normal is not None else [])):
        a[k] = col
    if rgb is not None:
        a["red"], a["green"], a["blue"] = rgb.T
    head = ["ply", "format binary_little_endian 1.0", f"element vertex {len(v)}"]
    head += [f"property {'float' if t == '<f4' else 'uchar'} {k}" for k, t in fields]
    if f is not None:
        head += [f"element face {len(f)}", "property list uchar int vertex_indices"]
    with open(path, "wb") as out:
        out.write(("\n".join(head) + "\nend_header\n").encode())
        out.write(a.tobytes())
        if f is not None:
            g = np.empty(len(f), [("n", "u1"), ("i", "<i4", 3)])
            g["n"], g["i"] = 3, f
            out.write(g.tobytes())


class Eyes:
    """사진들의 자리: 월드 → 카메라 R, t, 초점거리 f, 중심 c (픽셀)"""

    def __init__(self, sparse):
        cams = read_cameras(f"{sparse}/cameras.bin")
        images = sorted(read_images_obs(f"{sparse}/images.bin"), key=lambda im: im[0])
        self.names = [im[0] for im in images]
        self.R = np.stack([quat_to_R(im[1]) for im in images])
        self.t = np.stack([im[2] for im in images])
        self.f = np.array([cams[im[3]][3][0] for im in images])
        self.c = np.array([cams[im[3]][3][2:4] if cams[im[3]][0] == "PINHOLE" else cams[im[3]][3][1:3] for im in images], float)
        self.wh = [(int(cams[im[3]][1]), int(cams[im[3]][2])) for im in images]
        self.size = float(max(max(q) for q in self.wh))
        # 자리를 찾을 때 쓴 특징점: 겹쳐 재는 점이 모자란 사진도 제자리에 붙들어 준다
        pts = read_points(f"{sparse}/points3D.bin")
        at = {pid: k for k, pid in enumerate(pts)}
        self.X = np.array(list(pts.values()), float).reshape(-1, 3)
        obs = [(np.full(len(k := np.nonzero(im[5] >= 0)[0]), i), np.array([at[p] for p in im[5][k]], int), im[4][k]) for i, im in enumerate(images)]
        self.ci, self.pi, self.uv = (np.concatenate([o[k] for o in obs]) for k in range(3))

    def copy(self):
        new = object.__new__(Eyes)
        new.__dict__.update({k: v.copy() if isinstance(v, np.ndarray) else v for k, v in self.__dict__.items()})
        return new

    def look(self, i, v, w):
        """점 → (너비 w로 본 픽셀 자리, 카메라 좌표)"""
        y = v @ f32(self.R[i]).T + f32(self.t[i])
        s = w / self.wh[i][0]
        return torch.stack([(y[:, 0] / y[:, 2] * self.f[i] + self.c[i, 0]) * s, (y[:, 1] / y[:, 2] * self.f[i] + self.c[i, 1]) * s], -1), y


# ---------- 메시 ----------
def normals(v, f):
    a, b, c = v[f[:, 0]], v[f[:, 1]], v[f[:, 2]]
    n = torch.linalg.cross(b - a, c - a)
    out = torch.zeros_like(v)
    for k in range(3):
        out.index_add_(0, f[:, k], n)
    return F.normalize(out, dim=1)


def zbuffer(p, z, f, w, h):
    """p = 픽셀 자리, z = 깊이 → 깊이 지도 (빈 곳 1e9). 작은 세모가 대부분이라 크기별로 묶어 네모 안의 픽셀을 모두 넣어 본다"""
    a, b, c = p[f[:, 0]], p[f[:, 1]], p[f[:, 2]]
    lo = torch.minimum(torch.minimum(a, b), c).clamp(-1e6, 1e6).floor().long()
    hi = torch.maximum(torch.maximum(a, b), c).clamp(-1e6, 1e6).ceil().long()
    size = (hi - lo).amax(1)
    area = (b[:, 0] - a[:, 0]) * (c[:, 1] - a[:, 1]) - (c[:, 0] - a[:, 0]) * (b[:, 1] - a[:, 1])
    ok = (z[f] > 0).all(1) & (hi >= 0).all(1) & (lo[:, 0] < w) & (lo[:, 1] < h) & (area.abs() > 1e-9)
    out = torch.full((w * h,), 1e9, device=D)
    flat, low = 1 / z, 0
    for side in (2, 4, 8, 16, 32, 64, 128, 256):
        ids = torch.nonzero(ok & (size > low) & ((size <= side) if side < 256 else True))[:, 0]
        low = side
        o = torch.arange(side, device=D)
        oy, ox = torch.meshgrid(o, o, indexing="ij")
        o = torch.stack([ox, oy], -1).view(-1, 2)
        for k in ids.split(max(1, 20_000_000 // (side * side))):
            q = lo[k][:, None] + o[None]
            x = q.float() + 0.5
            A, B, C, d = a[k][:, None], b[k][:, None], c[k][:, None], area[k][:, None]
            w1 = ((x[..., 0] - A[..., 0]) * (C[..., 1] - A[..., 1]) - (C[..., 0] - A[..., 0]) * (x[..., 1] - A[..., 1])) / d
            w2 = ((B[..., 0] - A[..., 0]) * (x[..., 1] - A[..., 1]) - (x[..., 0] - A[..., 0]) * (B[..., 1] - A[..., 1])) / d
            w0 = 1 - w1 - w2
            on = (w0 >= -1e-4) & (w1 >= -1e-4) & (w2 >= -1e-4) & (q >= 0).all(-1) & (q[..., 0] < w) & (q[..., 1] < h)
            g = f[k]
            deep = 1 / (w0 * flat[g[:, 0]][:, None] + w1 * flat[g[:, 1]][:, None] + w2 * flat[g[:, 2]][:, None])
            out.scatter_reduce_(0, (q[..., 1] * w + q[..., 0])[on], deep[on], "amin")
    return out.view(h, w)


class Net:
    """메시의 이웃 관계"""

    def __init__(self, f, n):
        e = torch.cat([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]])
        e = torch.unique(torch.cat([e, e.flip(1)]).mul(torch.tensor([n, 1], device=D)).sum(1))
        self.a, self.b, self.n = e // n, e % n, n
        once = self.a < self.b
        self.a1, self.b1 = self.a[once], self.b[once]
        self.count = torch.zeros(n, device=D).index_add_(0, self.a, torch.ones(len(e), device=D))

    def sum(self, x):
        return torch.zeros_like(x).index_add_(0, self.a, x[self.b])

    def smooth(self, x, times):
        for _ in range(times):
            x = F.normalize(x + self.sum(x), dim=1)
        return x


def split(v, f, *more):
    """세모 하나를 넷으로. more = 꼭짓점마다의 값들"""
    n = len(v)
    e = torch.sort(torch.cat([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]]), 1)[0]
    u, at = torch.unique(e[:, 0] * n + e[:, 1], return_inverse=True)
    a, b, m = u // n, u % n, at.view(3, -1).T + n
    half = lambda x: torch.cat([x, (x[a] + x[b]) / 2])
    f = torch.cat([torch.stack([f[:, 0], m[:, 0], m[:, 2]], 1), torch.stack([f[:, 1], m[:, 1], m[:, 0]], 1), torch.stack([f[:, 2], m[:, 2], m[:, 1]], 1), m])
    return half(v), f, *[half(x) for x in more]


def edge_length(v, net):
    return float((v[net.a1] - v[net.b1]).norm(dim=1).median())


def visible(eyes, i, v, nn, f, w, h, slack=0.0025, steep=0.25):
    """→ 픽셀 자리, 카메라 좌표, 마주 보는 정도, 보이나, 깊이 지도"""
    p, y = eyes.look(i, v, w)
    z = y[:, 2]
    deep = zbuffer(p, z, f, w, h)
    front = -F.max_pool2d(-deep[None, None], 3, 1, 1)[0, 0]
    facing = -(nn @ f32(eyes.R[i]).T * F.normalize(y, dim=1)).sum(1)
    on = (z > 0) & (p[:, 0] > 4) & (p[:, 1] > 4) & (p[:, 0] < w - 5) & (p[:, 1] < h - 5)
    x, r = p[:, 0].clamp(0, w - 1).long(), p[:, 1].clamp(0, h - 1).long()
    return p, y, facing, on & (z < front[r, x] * (1 + slack / facing.clamp_min(steep))), deep


# ---------- 자리 맞추기 ----------
def triangulate(eyes, ci, pi, uv, m, X, robust, rounds=8):
    """자리를 두고 점만 다시 놓는다"""
    T = lambda a: torch.as_tensor(np.asarray(a), dtype=torch.float64, device=D)
    c, g = torch.as_tensor(ci, device=D), torch.as_tensor(pi, device=D)
    R, t, f = T(eyes.R)[c], T(eyes.t)[c], T(eyes.f)[c]
    p = (T(uv) - T(eyes.c)[c]) / f[:, None]
    A = torch.stack([R[:, 0] - p[:, :1] * R[:, 2], R[:, 1] - p[:, 1:] * R[:, 2]], 1)
    b = torch.stack([p[:, 0] * t[:, 2] - t[:, 0], p[:, 1] * t[:, 2] - t[:, 1]], -1)
    X, w = None if X is None else T(X), torch.ones(len(c), dtype=torch.float64, device=D)
    for _ in range(rounds):
        if X is not None:
            y = (R @ X[g][..., None])[..., 0] + t
            z = y[:, 2].clamp_min(1e-6)
            w = 1 / (1 + ((y[:, :2] / z[:, None] - p).norm(dim=1) * f / robust) ** 2).sqrt() / z ** 2
        Aw = A.transpose(1, 2) * w[:, None, None]
        H = torch.zeros(m, 3, 3, dtype=torch.float64, device=D).index_add_(0, g, Aw @ A)
        r = torch.zeros(m, 3, dtype=torch.float64, device=D).index_add_(0, g, (Aw @ b[..., None])[..., 0])
        X = torch.linalg.solve(H + 1e-12 * torch.eye(3, dtype=torch.float64, device=D), r[..., None])[..., 0]
    return X.cpu().numpy()


def bundle(eyes, X, ci, pi, uv, W, robust=0.6, rounds=25, loose=0.01):
    """묶음 조정: 사진마다 자세 + 초점거리 + 중심(처음 값에서 loose만큼 묶음), 점. W = 관측마다 믿을 정도 2x2"""
    T = lambda a: torch.as_tensor(np.asarray(a), dtype=torch.float64, device=D)
    R, t, f, c, X, uv, W = T(eyes.R), T(eyes.t), T(eyes.f), T(eyes.c), T(X), T(uv), T(W)
    n, m, size = len(R), len(X), eyes.size
    f0, c0, N = T(eyes.f0), T(eyes.c0), 9 * n
    order = torch.argsort(torch.as_tensor(pi, device=D), stable=True)
    ci, pi, uv, W = torch.as_tensor(ci, device=D)[order], torch.as_tensor(pi, device=D)[order], uv[order], W[order]
    count = torch.bincount(pi, minlength=m)
    start = torch.cumsum(count, 0) - count
    groups = []  # 본 사진의 수가 같은 점끼리
    for k in torch.unique(count).tolist():
        if k:
            groups += [(q, k) for q in torch.nonzero(count == k)[:, 0].split(max(1, int(2e7 // (81 * k * k))))]
    eye2, eye3 = (torch.eye(k, dtype=torch.float64, device=D) for k in (2, 3))
    flat = torch.eye(n, dtype=torch.float64, device=D) - 1 / n
    fi = 9 * torch.arange(n, device=D) + 6

    def skew(v):
        o = torch.zeros_like(v[:, 0])
        return torch.stack([o, -v[:, 2], v[:, 1], v[:, 2], o, -v[:, 0], -v[:, 1], v[:, 0], o], -1).view(-1, 3, 3)

    def turn(w):
        a = w.norm(dim=-1, keepdim=True)
        k, a = skew(w / a.clamp_min(1e-12)), a[..., None]
        return eye3 + torch.sin(a) * k + (1 - torch.cos(a)) * k @ k

    def see(R, t, f, c, X):
        y = (R[ci] @ X[pi][..., None])[..., 0] + t[ci]
        q = y[:, :2] / y[:, 2:]
        return q * f[ci][:, None] + c[ci], y, q

    def cost(R, t, f, c, X):
        e = (W @ (see(R, t, f, c, X)[0] - uv)[..., None])[..., 0].norm(dim=1)
        l = torch.log(f / f0)
        return (2 * robust ** 2 * ((1 + (e / robust) ** 2).sqrt() - 1)).sum() + (((l - l.mean()) / loose) ** 2).sum() + (((c - c0) / size / loose) ** 2).sum()

    best, lam = cost(R, t, f, c, X), 1e-4
    for _ in range(rounds):
        p, y, q = see(R, t, f, c, X)
        e = (W @ (p - uv)[..., None])[..., 0]
        w = 1 / (1 + (e ** 2).sum(1) / robust ** 2).sqrt()
        iz, o = 1 / y[:, 2], torch.zeros(len(e), dtype=torch.float64, device=D)
        dq = torch.stack([torch.stack([iz, o, -q[:, 0] * iz], -1), torch.stack([o, iz, -q[:, 1] * iz], -1)], 1) * f[ci][:, None, None]
        Jy = W @ dq
        A = torch.cat([-Jy @ skew(y - t[ci]), Jy, W @ (q * f[ci][:, None])[..., None], W * size], -1)
        s = w.sqrt()[:, None, None]
        A, Jp, e = A * s, Jy @ R[ci] * s, e * s[..., 0]
        V = torch.zeros(m, 3, 3, dtype=torch.float64, device=D).index_add_(0, pi, Jp.transpose(1, 2) @ Jp)
        bp = torch.zeros(m, 3, dtype=torch.float64, device=D).index_add_(0, pi, (Jp.transpose(1, 2) @ e[..., None])[..., 0])
        E = A.transpose(1, 2) @ Jp
        ix = 9 * ci[:, None] + torch.arange(9, device=D)
        H = torch.zeros(N * N, dtype=torch.float64, device=D).index_add_(0, (ix[:, :, None] * N + ix[:, None, :]).reshape(-1), (A.transpose(1, 2) @ A).reshape(-1)).view(N, N)
        b = torch.zeros(N, dtype=torch.float64, device=D).index_add_(0, ix.reshape(-1), (A.transpose(1, 2) @ e[..., None])[..., 0].reshape(-1))
        l = torch.log(f / f0)
        H[fi[:, None], fi[None]] += flat / loose ** 2
        b[fi] += (l - l.mean()) / loose ** 2
        for k in (0, 1):
            H[fi + 1 + k, fi + 1 + k] += 1 / loose ** 2
            b[fi + 1 + k] += (c[:, k] - c0[:, k]) / size / loose ** 2
        better = False
        for _ in range(8):
            Vi = torch.linalg.inv(V + (lam * V.diagonal(dim1=1, dim2=2).mean(1) + 1e-12)[:, None, None] * eye3)
            S = H.clone()
            S.diagonal().add_(lam * H.diagonal() + 1e-9)
            S, EV = S.view(-1), E @ Vi[pi]
            rhs = (-b).index_add(0, ix.reshape(-1), (EV @ bp[pi][..., None])[..., 0].reshape(-1))
            for ids, k in groups:
                at = (start[ids][:, None] + torch.arange(k, device=D)[None]).reshape(-1)
                e1, e2, ii = EV[at].view(len(ids), k * 9, 3), E[at].view(len(ids), k * 9, 3), ix[at].view(len(ids), k * 9)
                S.index_add_(0, (ii[:, :, None] * N + ii[:, None, :]).reshape(-1), -(e1 @ e2.transpose(1, 2)).reshape(-1))
            dx = torch.linalg.solve(S.view(N, N), rhs)
            z = bp.index_add(0, pi, (E.transpose(1, 2) @ dx[ix][..., None])[..., 0])
            Q = dx.view(n, 9)
            new = (turn(Q[:, :3]) @ R, t + Q[:, 3:6], f * torch.exp(Q[:, 6]), c + Q[:, 7:] * size, X - (Vi @ z[..., None])[..., 0])
            now = cost(*new)
            if now < best:
                better = True
                break
            lam *= 5
        if not better:
            break
        gain = float((best - now) / best)
        (R, t, f, c, X), best, lam = new, now, max(lam / 6, 1e-10)
        if gain < 1e-5:
            break
    left = torch.zeros(len(pi), dtype=torch.float64, device=D)
    left[order] = (see(R, t, f, c, X)[0] - uv).norm(dim=1)
    eyes.R, eyes.t, eyes.f, eyes.c = (a.cpu().numpy() for a in (R, t, f, c))
    return X.cpu().numpy(), left.cpu().numpy()


class Overlay:
    """사진 j를 메시의 깊이로 사진 i의 자리에 옮겨 놓고 남은 어긋남을 잰다"""

    HALF = 10  # 겹쳐 보는 조각의 반 폭

    def __init__(self, eyes, grays, masks, side):
        self.eyes, self.n = eyes, len(grays)
        self.s = [min(1.0, side / max(g.shape)) for g in grays]
        small = [cv2.resize(g, None, fx=s, fy=s, interpolation=cv2.INTER_AREA) if s < 1 else g for g, s in zip(grays, self.s)]
        self.gray = [torch.from_numpy(g).to(D) for g in small]
        inner = [cv2.erode(cv2.resize(m, g.shape[::-1], interpolation=cv2.INTER_NEAREST), np.ones((7, 7))) for m, g in zip(masks, small)]
        self.mask = [torch.from_numpy(m).to(D) for m in inner]
        self.deep = [None] * self.n
        at = -np.einsum("nji,nj->ni", eyes.R, eyes.t)
        at /= np.linalg.norm(at, axis=1, keepdims=True)
        apart = np.degrees(np.arccos(np.clip(at @ at.T, -1, 1)))
        np.fill_diagonal(apart, 999)
        self.near = [[int(j) for j in np.argsort(np.where(a < 4, a + 40, a))[:7] if a[j] < 55] for a in apart]

    def draw(self, v, f):
        for i in range(self.n):
            h, w = self.gray[i].shape
            p, y = self.eyes.look(i, v, w)
            z = zbuffer(p, y[:, 2], f, w, h)
            self.deep[i] = torch.where(z < 1e8, z, torch.zeros_like(z))

    def depth(self, i, uv):
        w, h = self.eyes.wh[i]
        q = torch.stack([uv[..., 0] / w * 2 - 1, uv[..., 1] / h * 2 - 1], -1)
        return F.grid_sample(self.deep[i][None, None], q.reshape(1, -1, 1, 2).float(), mode="bilinear", align_corners=False, padding_mode="zeros").view(q.shape[:-1])

    def carry(self, i, j, uv):
        """사진 i의 픽셀 → 사진 j의 픽셀, 거기서의 깊이"""
        E, z = self.eyes, self.depth(i, uv)
        y = torch.cat([(uv - f32(E.c[i])) / E.f[i], torch.ones_like(uv[..., :1])], -1) * z[..., None]
        R = E.R[j] @ E.R[i].T
        y = y @ f32(R).T + f32(E.t[j] - R @ E.t[i])
        return y[..., :2] / y[..., 2:].clamp_min(1e-6) * E.f[j] + f32(E.c[j]), y[..., 2]

    def pick(self, i, cell=22):
        """무늬가 뚜렷한 점 (칸마다 하나)과 그 무늬의 방향"""
        g = self.gray[i].float()[None, None]
        h, w = g.shape[2:]
        gx, gy = (g[..., 1:-1, 2:] - g[..., 1:-1, :-2]) / 2, (g[..., 2:, 1:-1] - g[..., :-2, 1:-1]) / 2
        k = torch.exp(-torch.arange(-9, 10, device=D, dtype=torch.float32) ** 2 / 18)
        k = (k / k.sum())
        T = F.pad(torch.cat([gx * gx, gx * gy, gy * gy]), (10, 10, 10, 10), mode="replicate")
        a, b, c = F.conv2d(F.conv2d(T, k.view(1, 1, 1, -1)), k.view(1, 1, -1, 1))[:, 0]
        mid, dif = (a + c) / 2, ((a - c) ** 2 / 4 + b * b).sqrt()
        score = (mid - dif) + 0.15 * (mid + dif)
        score[:14] = score[-14:] = 0
        score[:, :14] = score[:, -14:] = 0
        val, at = (x.reshape(-1) for x in F.max_pool2d(score[None, None], cell, return_indices=True))
        y, x = at // w, at % w
        on = (val > 0.6) & (self.mask[i][y, x] > 0) & (self.deep[i][y, x] > 0)
        y, x = y[on], x[on]
        e, U = torch.linalg.eigh(torch.stack([a[y, x], b[y, x], b[y, x], c[y, x]], -1).view(-1, 2, 2))
        e = (e / (e + 2)).clamp(0, 1).sqrt()  # 곧은 선은 선을 따라서는 믿지 않는다
        W = (U * e[:, None]) @ U.transpose(1, 2)
        use = e[:, 1] > 0.7
        return torch.stack([x, y], -1)[use], W[use]

    def compare(self, i, j, q, reach, tol=0.02):
        """→ (잰 점의 번호, 사진 j에서의 자리, 어긋남) 또는 None. reach = 찾는 폭"""
        B, H = self.HALF + reach + 1, self.HALF
        o = torch.arange(-B, B + 1, device=D, dtype=torch.float32)
        oy, ox = torch.meshgrid(o, o, indexing="ij")
        uv = (q[:, None, None].float() + torch.stack([ox, oy], -1)[None] + 0.5) / self.s[i]
        mid, z = self.carry(i, j, uv[:, B, B])
        w, h = self.eyes.wh[j]
        ok = (mid > 20).all(1) & (mid[:, 0] < w - 20) & (mid[:, 1] < h - 20) & (z > 0)
        keep = torch.nonzero(ok & ((self.depth(j, mid) - z).abs() < tol * z))[:, 0]
        if len(keep) < 5:
            return None
        q, uv = q[keep], uv[keep]
        to, z = self.carry(i, j, uv)
        seen = ((self.depth(j, to) - z).abs() < tol * z) & (self.depth(i, uv) > 0)
        gj, gi, side = self.gray[j], self.gray[i], 2 * B + 1
        g = to * self.s[j] / torch.tensor([gj.shape[1], gj.shape[0]], device=D) * 2 - 1
        b = F.grid_sample(gj.float()[None, None], g.view(1, len(q), -1, 2), mode="bilinear", align_corners=False, padding_mode="border").view(len(q), side, side)
        o = torch.arange(-H - 1, H + 2, device=D)
        a = gi[(q[:, 1, None, None] + o[None, :, None]).clamp(0, gi.shape[0] - 1), (q[:, 0, None, None] + o[None, None]).clamp(0, gi.shape[1] - 1)].float()
        gx, gy, a = (a[:, 1:-1, 2:] - a[:, 1:-1, :-2]) / 2, (a[:, 2:, 1:-1] - a[:, :-2, 1:-1]) / 2, a[:, 1:-1, 1:-1]
        k = torch.exp(-torch.arange(-H, H + 1, device=D, dtype=torch.float32) ** 2 / (2 * 6.5 ** 2))
        k = k[:, None] * k[None]
        k = k / k.sum()
        a0 = a - (a * k).sum((1, 2), keepdim=True)
        asd = (a0 ** 2 * k).sum((1, 2), keepdim=True).sqrt() + 1e-3
        # 거칠게: 두 칸씩 옮겨 가며 가장 닮은 곳
        half = lambda x: F.avg_pool2d(x[None], 2, stride=2)[0]
        a2, b2 = half(a[:, :2 * H, :2 * H]), half(b[:, 1:1 + 2 * H + 2 * reach, 1:1 + 2 * H + 2 * reach])
        a2 = a2 - a2.mean((1, 2), keepdim=True)
        num = F.conv2d(b2[None], a2[:, None], groups=len(a2))[0] / (H * H)
        box = lambda x: F.avg_pool2d(x[None], H, stride=1)[0]
        near = num / ((box(b2 ** 2) - box(b2) ** 2).clamp_min(1e-3).sqrt() * (a2 ** 2).mean((1, 2), keepdim=True).sqrt() + 1e-3)
        at = near.view(len(q), -1).argmax(1)
        flow = torch.stack([(at % near.shape[2]) * 2.0 - reach, (at // near.shape[2]) * 2.0 - reach], -1)
        # 곱게: 기울기로 소수점까지
        G = torch.stack([(gx * gx * k).sum((1, 2)), (gx * gy * k).sum((1, 2)), (gx * gy * k).sum((1, 2)), (gy * gy * k).sum((1, 2))], -1).view(-1, 2, 2)
        G = torch.linalg.inv(G + 1e-2 * torch.eye(2, device=D))
        o = torch.arange(-H, H + 1, device=D, dtype=torch.float32)
        yy, xx = torch.meshgrid(o, o, indexing="ij")
        base = torch.stack([xx, yy], -1)[None] + B + 0.5
        at = lambda img, x, mode: F.grid_sample(img[:, None], (base + x[:, None, None]) / side * 2 - 1, mode=mode, align_corners=False, padding_mode="border")[:, 0]
        first = flow
        for _ in range(10):
            w0 = at(b, flow, "bicubic")
            w0 = w0 - (w0 * k).sum((1, 2), keepdim=True)
            e = (a0 - w0 / ((w0 ** 2 * k).sum((1, 2), keepdim=True).sqrt() + 1e-3) * asd) * k
            step = (G @ torch.stack([(gx * e).sum((1, 2)), (gy * e).sum((1, 2))], -1)[..., None])[..., 0]
            flow = flow + step.clamp(-1.5, 1.5)
        w0 = at(b, flow, "bicubic")
        w0 = w0 - (w0 * k).sum((1, 2), keepdim=True)
        same = (a0 * w0 * k).sum((1, 2)) / (asd[:, 0, 0] * (w0 ** 2 * k).sum((1, 2)).sqrt() + 1e-3)
        good = (same > 0.8) & (step.norm(dim=1) < 0.1) & ((flow - first).norm(dim=1) < 4) & (flow.abs().amax(1) < reach + 0.5) & ((at(seen.float(), flow, "nearest") * k).sum((1, 2)) > 0.9)
        if not good.any():
            return None
        q, flow = q[good], flow[good]
        return keep[good], self.carry(i, j, (q + 0.5 + flow) / self.s[i])[0], flow

    def settle(self, v, f, reach):
        """남은 어긋남을 재서 자리를 고친다. 메시가 좌표의 기준이라 메시는 그대로 두고 자리만 메시에 맞춘다 → 고치기 전의 어긋남(px)"""
        E, half = self.eyes, self.eyes.size / 4096
        self.draw(v, f)
        pi, ci, uv, W, hz, flows, m = [], [], [], [], [], [], 0
        for i in range(self.n):
            q, Wt = self.pick(i)
            if not len(q):
                continue
            hits = [(j, self.compare(i, j, q, reach)) for j in self.near[i]]
            count = torch.ones(len(q), device=D)
            for _, hit in hits:
                if hit:
                    count[hit[0]] += 1
            use = count >= 3
            new, k = torch.cumsum(use, 0) - 1 + m, int(use.sum())
            m += k
            here = (q[use] + 0.5) / self.s[i]
            pi.append(new[use]), ci.append(torch.full((k,), i, device=D)), uv.append(here), hz.append(self.depth(i, here))
            W.append(torch.eye(2, device=D)[None].expand(k, 2, 2) * 1.5 * self.s[i])
            for j, hit in hits:
                if hit:
                    u = use[hit[0]]
                    a = hit[0][u]
                    pi.append(new[a]), ci.append(torch.full((len(a),), j, device=D)), uv.append(hit[1][u]), W.append(Wt[a] * self.s[j])
                    flows.append((Wt[a] @ hit[2][u][..., None])[..., 0].norm(dim=1) / self.s[i])
        if m < 60:  # 무늬가 거의 없는 물체
            return None
        num = lambda l: torch.cat(l).cpu().numpy()
        pi, ci, uv, W, hz, flows = num(pi), num(ci), num(uv).astype(float), num(W).astype(float), num(hz), num(flows)
        X = triangulate(E, ci, pi, uv, m, None, E.size / 1600)
        first = np.unique(pi, return_index=True)[1]
        i, u = ci[first], uv[first]
        ray = np.concatenate([(u - E.c[i]) / E.f[i][:, None], np.ones((m, 1))], 1) * hz[:, None]
        M = np.einsum("nji,nj->ni", E.R[i], ray - E.t[i])  # 같은 점의 메시 위 자리
        E.X = triangulate(E, E.ci, E.pi, E.uv, len(E.X), E.X, E.size / 1600, 4)
        weak = np.repeat(np.eye(2)[None] * 0.2 / half, len(E.ci), 0)
        both, _ = bundle(E, np.concatenate([X, E.X]), np.concatenate([ci, E.ci]), np.concatenate([pi, E.pi + m]), np.concatenate([uv, E.uv]), np.concatenate([W, weak]))
        X = both[:m]
        # 크기와 방향을 메시에 되맞춘다
        w = np.ones(m)
        for _ in range(10):
            a, b = (w[:, None] * X).sum(0) / w.sum(), (w[:, None] * M).sum(0) / w.sum()
            U, s, Vt = np.linalg.svd((w[:, None] * (M - b)).T @ (X - a))
            Z = np.diag([1, 1, np.sign(np.linalg.det(U @ Vt))])
            Q, k = U @ Z @ Vt, (s * np.diag(Z)).sum() / (w * ((X - a) ** 2).sum(1)).sum()
            r = np.linalg.norm(k * (X - a) @ Q.T + b - M, axis=1)
            w = 1 / (1 + (r / max(1e-6, np.median(r))) ** 2)
        C = k * (-np.einsum("nji,nj->ni", E.R, E.t) - a) @ Q.T + b
        E.R = E.R @ Q.T
        E.t = -np.einsum("nij,nj->ni", E.R, C)
        E.X = k * (both[m:] - a) @ Q.T + b
        return float(np.median(flows) / half)


# ---------- 사진으로 모양 맞추기 ----------
class Pile:
    """모든 사진을 한 줄로 이어 붙인 그림 (축척별). 꼭짓점마다 다른 사진을 한꺼번에 읽는다"""

    def __init__(self, grays, levels=3):
        self.levels = []
        for l in range(levels):
            g = grays if l == 0 else [cv2.resize(a, (max(2, a.shape[1] >> l), max(2, a.shape[0] >> l)), interpolation=cv2.INTER_AREA) for a in grays]
            tell = lambda x: torch.tensor(x, device=D)
            self.levels.append((torch.from_numpy(np.concatenate([a.reshape(-1) for a in g])).to(D), tell(np.cumsum([0] + [a.size for a in g])[:-1].tolist()),
                                tell([a.shape[1] for a in g]), tell([a.shape[0] for a in g]),
                                tell([[a.shape[1] / b.shape[1], a.shape[0] / b.shape[0]] for a, b in zip(g, grays)]).float()))

    def read(self, level, which, x, y):
        flat, off, w, h, s = self.levels[level]
        view = which.shape + (1,) * (x.dim() - which.dim())
        W, H, o = w[which].view(view), h[which].view(view), off[which].view(view)
        x, y = x * s[which][..., 0].view(view) - 0.5, y * s[which][..., 1].view(view) - 0.5
        x0, y0 = x.floor(), y.floor()
        fx, fy, x0, y0 = x - x0, y - y0, x0.long(), y0.long()
        on = (x0 >= 0) & (y0 >= 0) & (x0 < W - 1) & (y0 < H - 1)
        k = o + torch.minimum(y0.clamp_min(0), H - 2) * W + torch.minimum(x0.clamp_min(0), W - 2)
        g = lambda k: flat[k].float()
        return (g(k) * (1 - fx) + g(k + 1) * fx) * (1 - fy) + (g(k + W) * (1 - fx) + g(k + W + 1) * fx) * fy, on


def measure(eyes, pile, insides, v, f, net, level, reach, steps, r, most=6, cell=0.0015):
    """꼭짓점을 법선 방향으로 옮겨 보며 사진들이 얼마나 겹치나 → 옮길 폭들, 비용 (N, steps), 믿음 (N), 법선"""
    N, n = len(v), len(eyes.names)
    nn = net.smooth(normals(v, f), 2)
    R, t, K, c = f32(eyes.R), f32(eyes.t), f32(eyes.f), f32(eyes.c)
    at = -torch.einsum("nji,nj->ni", R, t)
    score, best, wide = torch.zeros(N, n, device=D), torch.zeros(N, dtype=torch.long, device=D), (r << level) // 2 + 1
    for i in range(n):
        w, h = eyes.wh[i][0] // 2, eyes.wh[i][1] // 2
        p, y, facing, seen, deep = visible(eyes, i, v, nn, f, w, h)
        x, q = p[:, 0].clamp(0, insides[i].shape[1] - 1).long(), p[:, 1].clamp(0, insides[i].shape[0] - 1).long()
        seen &= (facing > 0.25) & (torch.from_numpy(insides[i]).to(D)[q, x] > 0)
        # 조각에 앞뒤로 겹친 가장자리(턱과 목 사이)가 걸리면 뒤의 것까지 함께 재어 안쪽으로 밀린다
        z = y[:, 2]
        slope = 0.006 + 2 * wide * z / (K[i] * w / eyes.wh[i][0]) * (1 - facing ** 2).clamp_min(0).sqrt() / facing.clamp_min(0.2)
        far, close = (F.max_pool2d(a[None, None], 2 * wide + 1, 1, wide)[0, 0, q, x] for a in (deep, -deep))
        seen &= (far - z < slope) & (z + close < slope)
        score[:, i] = torch.where(seen, facing * K[i] / y[:, 2], torch.zeros_like(facing))
    top, best = score.max(1)
    look = lambda i: F.normalize(at[i] - v, dim=1)
    ref = F.normalize(at[best] - v, dim=1)
    for i in range(n):  # 가장 잘 보이는 사진과 10~30도 벌어진 사진들이 깊이를 가장 잘 알려 준다
        apart = torch.rad2deg(torch.acos((look(i) * ref).sum(1).clamp(-1, 1)))
        score[:, i] = torch.where((score[:, i] > 0) & (apart > 3.5) & (apart < 50), score[:, i] / top.clamp_min(1e-6) * torch.exp(-((apart - 16).abs() / 18) ** 2), torch.zeros_like(top))
    good, pal = score.topk(min(most, n - 1), 1)
    del score
    use = (top > 0) & ((good > 0).sum(1) >= 2)
    if net.n > 200_000:  # 조각이 꼭짓점 간격보다 훨씬 넓으니 촘촘한 메시에서는 칸마다 하나만 잰다
        key = ((v - v.amin(0)) / cell).long()
        key = (key[:, 0] * 100003 + key[:, 1]) * 100003 + key[:, 2]
        key[~use] = -1 - torch.arange(N, device=D)[~use]
        _, inv = torch.unique(key, return_inverse=True)
        pick = torch.full((int(inv.max()) + 1,), N, device=D).scatter_reduce_(0, inv, torch.arange(N, device=D), "amin")
        one = torch.zeros(N, dtype=torch.bool, device=D)
        one[pick] = True
        use &= one
    use = torch.nonzero(use)[:, 0]
    offs = torch.linspace(-reach, reach, steps, device=D)
    cost, trust = torch.zeros(N, steps, device=D), torch.zeros(N, device=D)
    step = float(1 << level)
    o = torch.arange(-r, r + 1, device=D, dtype=torch.float32) * step
    gy, gx = (g.reshape(-1) for g in torch.meshgrid(o, o, indexing="ij"))
    soft = torch.exp(-(gx ** 2 + gy ** 2) / (2 * (r * 0.7 * step) ** 2))
    P, lead = len(gx), torch.tensor([1.0, 0.8, 0.5], device=D)
    for q in use.split(max(300, int(2.4e7 // (steps * pal.shape[1] * P)))):
        i, j, has = best[q], pal[q], good[q] > 0
        Ri, ti = R[i], t[i]
        y = (Ri @ v[q][..., None])[..., 0] + ti
        pu, pv = (y[:, 0] / y[:, 2] * K[i] + c[i, 0])[:, None] + gx, (y[:, 1] / y[:, 2] * K[i] + c[i, 1])[:, None] + gy
        A, _ = pile.read(level, i, pu, pv)
        ray = torch.stack([(pu - c[i, 0:1]) / K[i][:, None], (pv - c[i, 1:2]) / K[i][:, None], torch.ones_like(pu)], -1)
        nc = (Ri @ nn[q][..., None])[..., 0]
        den = (ray * nc[:, None]).sum(-1)
        den = torch.where(den.abs() < 0.08, torch.full_like(den, -0.08), den)
        bw = soft * torch.exp(-(A - A[:, P // 2:P // 2 + 1]).abs() / 22) + 1e-4  # 색이 다른 것은 다른 면일 수 있다
        bw = bw / bw.sum(1, keepdim=True)
        a0 = A - (A * bw).sum(1, keepdim=True)
        av = (a0 ** 2 * bw).sum(1)
        z = ((y * nc).sum(-1)[:, None] + offs[None])[..., None] / den[:, None]
        X = (ray[:, None] * z[..., None] - ti[:, None, None]) @ Ri[:, None]
        yj = torch.einsum("qkab,qdpb->qkdpa", R[j], X) + t[j][:, :, None, None]
        z = yj[..., 2].clamp_min(1e-4)
        B, on = pile.read(level, j, yj[..., 0] / z * K[j][..., None, None] + c[j][..., 0][..., None, None], yj[..., 1] / z * K[j][..., None, None] + c[j][..., 1][..., None, None])
        w = bw[:, None, None]
        b0 = B - (B * w).sum(-1, keepdim=True)
        same = (b0 * a0[:, None, None] * w).sum(-1) / ((av[:, None, None] + 4) * ((b0 ** 2 * w).sum(-1) + 4)).sqrt()
        same = torch.where(has[..., None] & on.all(-1), same, torch.full_like(same, -1.0))
        top3 = same.topk(min(3, same.shape[1]), 1).values
        k = (top3 > -1).float() * lead[None, :top3.shape[1], None]
        cost[q] = 1 - (top3 * k).sum(1) / k.sum(1).clamp_min(1e-6)
        trust[q] = av / (av + 30) * (has.sum(1) >= 2)
    # 이웃과 비용을 나눈다
    share, weight = cost * trust[:, None], trust.clone()
    for _ in range(2):
        share, weight = share + 0.5 * net.sum(share), weight + 0.5 * net.sum(weight)
    cost = torch.where(weight[:, None] > 1e-4, share / weight.clamp_min(1e-6)[:, None], torch.ones_like(cost))
    return offs, cost, trust, nn


class Rims:
    """사진 속 물체의 윤곽선. 비스듬한 가장자리는 사진끼리 겹쳐 재기 어렵지만, 그 자리는 마스크의 윤곽이 정확히 안다"""

    FAR = 14  # 이보다 멀리(반으로 줄인 사진의 픽셀) 어긋난 윤곽은 짝으로 보지 않는다

    def __init__(self, fulls):
        def one(a):
            d = self.signed(a == 255)
            near = cv2.dilate((a == 0).astype(np.uint8), np.ones((25, 25)))  # 앞에 걸친 다른 것의 둘레
            near[:12] = near[-12:] = 1
            near[:, :12] = near[:, -12:] = 1
            return np.where(near > 0, 99, d.clip(-90, 90)).astype(np.float16)

        with ThreadPoolExecutor(8) as pool:
            self.line = [torch.from_numpy(a).to(D) for a in pool.map(one, fulls)]

    @staticmethod
    def signed(solid):
        """윤곽까지의 거리: 안쪽 +, 바깥쪽 -"""
        solid = solid.astype(np.uint8)
        far = lambda a: cv2.distanceTransform(a, cv2.DIST_L2, 5)
        return np.where(solid > 0, far(solid) - 0.5, 0.5 - far(1 - solid))

    def pull(self, eyes, v, f, nn):
        """→ 꼭짓점을 법선 방향으로 얼마나 옮겨야 윤곽이 맞나, 그렇게 말한 사진의 수"""
        total, count = torch.zeros(len(v), device=D), torch.zeros(len(v), device=D)
        for i, line in enumerate(self.line):
            h, w = line.shape
            p, y = eyes.look(i, v, w)
            z, k = y[:, 2], eyes.f[i] * w / eyes.wh[i][0]
            deep = zbuffer(p, z, f, w, h)
            mine = f32(self.signed((deep < 1e8).cpu().numpy()))
            front = -F.max_pool2d(-deep[None, None], 7, 1, 3)[0, 0]
            nc = nn @ f32(eyes.R[i]).T
            x, r = p[:, 0].clamp(2, w - 3).long(), p[:, 1].clamp(2, h - 3).long()
            on = (z > 0) & (p[:, 0] > 4) & (p[:, 1] > 4) & (p[:, 0] < w - 5) & (p[:, 1] < h - 5) & (z < front[r, x] * 1.01)
            on &= ((nc * F.normalize(y, dim=1)).sum(1).abs() < 0.3) & (mine[r, x].abs() < 2.5)
            ids = torch.nonzero(on)[:, 0]
            x, r, z = x[ids], r[ids], z[ids]
            away = line[r, x].float() - mine[r, x]  # + = 물체가 더 바깥까지 있다
            go = (nc[ids, :2] - y[ids, :2] / z[:, None] * nc[ids, 2:]) * k / z[:, None]  # 법선을 따라 옮길 때 사진에서 움직이는 픽셀
            slope = -torch.stack([line[r, x + 2] - line[r, x - 2], line[r + 2, x] - line[r - 2, x]], -1).float()
            along = (F.normalize(slope, dim=1) * go).sum(1)
            good = (away.abs() < self.FAR) & (along > 0.6 * go.norm(dim=1)) & (slope.norm(dim=1) < 8)
            total.index_add_(0, ids[good], away[good] / along[good])
            count.index_add_(0, ids[good], torch.ones(int(good.sum()), device=D))
        return total / count.clamp_min(1), count


def folds(eyes, v, f, nn, home, rim):
    """물체 안에서 앞뒤가 겹쳐 보이는 가장자리(턱과 목 사이)는 마스크에 윤곽이 없다. 학습한 자리(home)에 붙잡아 둔다"""
    count = torch.zeros(len(v), device=D)
    for i in range(len(eyes.names)):
        w, h = eyes.wh[i][0] // 2, eyes.wh[i][1] // 2
        p, y = eyes.look(i, v, w)
        z, deep = y[:, 2], zbuffer(p, y[:, 2], f, w, h)
        x, r = p[:, 0].clamp(0, w - 1).long(), p[:, 1].clamp(0, h - 1).long()
        front = -F.max_pool2d(-deep[None, None], 7, 1, 3)[0, 0, r, x]
        back = F.max_pool2d(torch.where(deep < 1e8, deep, torch.zeros_like(deep))[None, None], 7, 1, 3)[0, 0, r, x]
        side = ((nn @ f32(eyes.R[i]).T) * F.normalize(y, dim=1)).sum(1).abs() < 0.3
        count += (z > 0) & (p > 4).all(1) & (p[:, 0] < w - 5) & (p[:, 1] < h - 5) & side & (z < front * 1.003) & (back - z > 0.01)
    total = rim[1] + count
    return (rim[0] * rim[1] + ((home - v) * nn).sum(1) * count) / total.clamp_min(1), total


def shift(offs, cost, trust, net, reach, pull, sweeps, rim, rounds=8):
    """이웃과 부드럽게 이어지면서 비용이 가장 작은 옮김 → 옮길 폭, 믿음. rim = 윤곽이 말하는 (옮김, 사진 수)"""
    side = rim[1].clamp(max=3)
    u, far, steps = torch.zeros(len(trust), device=D), 0.6 * reach, len(offs)
    for _ in range(rounds):
        E = cost + (offs[None] - u[:, None]) ** 2 / (2 * far * far) * 0.35 + (offs[None] / reach) ** 2 * 0.02
        k = E.argmin(1).clamp(1, steps - 2)
        e0, e1, e2 = (E.gather(1, (k + s)[:, None])[:, 0] for s in (-1, 0, 1))
        bend = e0 - 2 * e1 + e2
        d = offs[k] + torch.where(bend > 1e-6, (0.5 * (e0 - e2) / bend).clamp(-0.5, 0.5), torch.zeros_like(bend)) * (offs[1] - offs[0])
        low = cost.min(1).values
        w = pull * trust * (cost.mean(1) - low).clamp(0, 1) * (1 - low).clamp(0, 1) * 6
        for _ in range(sweeps):
            u = (w * d + side * rim[0] + net.sum(u)) / (w + side + net.count + 0.03)  # 아무 사진도 못 본 곳은 제자리로 당긴다
        far = max(far * 0.75, 0.12 * reach)
    return u, w + side


def fit_photos(eyes, pile, insides, rims, v, f, net, levels, home):
    for level, reach, steps, r in levels:
        offs, cost, trust, nn = measure(eyes, pile, insides, v, f, net, level, reach, steps, r)
        u, w = shift(offs, cost, trust, net, reach, 5.0, 12, folds(eyes, v, f, nn, home, rims.pull(eyes, v, f, nn)))
        v = v + nn * u[:, None]
    for _ in range(3):
        w = (w + net.sum(w)) / (1 + net.count)
    return v, (w / 0.5).clamp(max=1)


# ---------- AI 법선의 결 ----------
class Grain:
    """물체만 자른 사진마다의 AI 법선"""

    def __init__(self, request, eyes):
        crops = Eyes(request["cropSparse"])
        at = {n: i for i, n in enumerate(eyes.names)}
        self.items = []

        def load(k):
            name, i = crops.names[k], at[crops.names[k]]
            q = imread(f"{request['normals']}/{os.path.splitext(name)[0]}.png", cv2.IMREAD_COLOR)[..., ::-1].astype(np.float32) / 255 * 2 - 1
            inside = (imread(f"{request['cropMasks']}/{name}.png", cv2.IMREAD_GRAYSCALE) == 255).astype(np.uint8)
            rim = cv2.resize(cv2.distanceTransform(inside, cv2.DIST_L2, 5), q.shape[1::-1], interpolation=cv2.INTER_AREA)
            s = crops.f[k] / eyes.f0[i]  # 자른 네모를 되찾아, 자리를 고쳐도 따라오게 한다
            return i, q / np.maximum(np.linalg.norm(q, axis=-1, keepdims=True), 1e-6), rim, s * q.shape[1] / crops.wh[k][0], eyes.c0[i] - crops.c[k] / s

        with ThreadPoolExecutor(8) as pool:
            self.items = list(pool.map(load, [k for k, n in enumerate(crops.names) if n in at]))

    def gather(self, eyes, v, f, net):
        """꼭짓점마다 여러 사진의 법선을 모은다 → 방향, 믿음, 메시의 법선"""
        nn = normals(v, f)
        wide, keep = net.smooth(nn, 6), []
        for i, q, rim, s, corner in self.items:
            h, w = q.shape[:2]
            y = v @ f32(eyes.R[i]).T + f32(eyes.t[i])
            z = y[:, 2]
            p = torch.stack([(y[:, 0] / z * eyes.f[i] + eyes.c[i, 0] - corner[0]) * s, (y[:, 1] / z * eyes.f[i] + eyes.c[i, 1] - corner[1]) * s], -1)
            deep = zbuffer(p, z, f, w, h)
            front = -F.max_pool2d(-deep[None, None], 5, 1, 2)[0, 0]
            x, r = p[:, 0].clamp(0, w - 1).long(), p[:, 1].clamp(0, h - 1).long()
            facing = -(nn @ f32(eyes.R[i]).T * F.normalize(y, dim=1)).sum(1)
            on = (z > 0) & (p > 2).all(1) & (p[:, 0] < w - 3) & (p[:, 1] < h - 3) & (facing > 0.15) & (z < deep[r, x] * (1 + 0.003 / facing.clamp_min(0.2)))
            g = torch.stack([p[:, 0] / w * 2 - 1, p[:, 1] / h * 2 - 1], -1)[None, None]
            read = lambda a: F.grid_sample(a[None], g, align_corners=False, mode="bilinear")[0, :, 0].T
            inner = read(f32(rim)[None])[:, 0]
            ids = torch.nonzero(on & (inner > 3))[:, 0]
            if len(ids) < 200:
                continue
            a = F.normalize(read(f32(q).permute(2, 0, 1)), dim=1)[ids]
            m = wide[ids] @ f32(eyes.R[i]).T
            # AI는 사진마다 통째로 몇 도씩 돌아간 답을 낸다: 메시와 맞는 쪽으로 되돌린다
            pick, trust = slice(None, None, max(1, len(ids) // 60000)), 1.0
            for _ in range(12):
                U, _, Vt = torch.linalg.svd((trust * m[pick]).T @ a[pick])
                Q = U @ torch.diag(torch.tensor([1.0, 1.0, float(torch.sign(torch.linalg.det(U @ Vt)))], device=D)) @ Vt
                e = torch.rad2deg(torch.acos((m[pick] * (a[pick] @ Q.T)).sum(1).clamp(-1, 1)))
                trust = 1 / (1 + (e / 12) ** 2)[:, None]
            gap = ((z - front[r, x]) / z).clamp_min(0)[ids]  # 바로 앞에 다른 것이 걸친 곳은 덜 믿는다
            back = ((F.max_pool2d(deep[None, None], 5, 1, 2)[0, 0, r, x] - z) / z).clamp_min(0)[ids]  # 뒤로 뚝 떨어지는 가장자리도
            weight = facing[ids] ** 3 * (eyes.f[i] * s / z[ids]) ** 2 * torch.exp(-(gap / 0.02) ** 2 - (back / 0.02) ** 2) * (inner[ids] / 12).clamp(max=1)
            keep.append((ids, a @ Q.T @ f32(eyes.R[i]), weight))
        total = torch.zeros_like(v)
        for ids, a, w in keep:
            total.index_add_(0, ids, a * w[:, None])
        mean = F.normalize(total, dim=1)
        for _ in range(4):  # 혼자 다른 사진은 덜 믿는다
            total, sure = torch.zeros_like(v), torch.zeros(len(v), device=D)
            for ids, a, w in keep:
                e = torch.rad2deg(torch.acos((a * mean[ids]).sum(1).clamp(-1, 1)))
                w = w / (1 + (e / 12) ** 2) ** 2
                total.index_add_(0, ids, a * w[:, None])
                sure.index_add_(0, ids, w)
            mean = F.normalize(total, dim=1)
        if not keep:
            return nn, sure * 0, nn
        return mean, (sure / sure[sure > 0].median()).clamp(max=1), nn

    def lay(self, eyes, base, f, net, held, rounds=2):
        """base = 사진으로 맞춘 메시, held = 꼭짓점마다 그 자리를 믿는 정도"""
        edge = edge_length(base, net)
        times = int(np.clip((LOW / edge) ** 2, 20, 2500))
        lo, hi = (edge / FREE) ** 2, (edge / HELD) ** 2
        out = base.double()
        axis = net.smooth(normals(base, f), 4)
        for _ in range(rounds):
            mean, sure, nn = self.gather(eyes, out.float(), f, net)
            goal = torch.where(sure[:, None] > 0, mean, net.smooth(nn, 20))
            k, want = sure.clamp_min(0.05)[:, None], goal
            for _ in range(200):  # 못 본 곳은 둘레의 방향을 이어 채운다
                want = F.normalize(k * goal + (1 - k) * net.sum(want) / net.count.clamp_min(1)[:, None] + 1e-9, dim=1)
            # 넓게 본 방향은 메시의 것으로 되돌린다 (AI의 넓은 굴곡은 믿지 않는다)
            a, b = self.broad(want, nn, net, times)
            ax = torch.linalg.cross(a, b)
            s, c = ax.norm(dim=1, keepdim=True), (a * b).sum(1, keepdim=True)
            ax = ax / s.clamp_min(1e-8)
            goal = F.normalize(want * c + torch.linalg.cross(ax, want) * s + ax * (ax * want).sum(1, keepdim=True) * (1 - c), dim=1)
            out = self.solve(base, goal, sure.clamp_min(0.05), net, axis, hi * held, lo, out)
        return out.float()

    @staticmethod
    def broad(want, nn, net, times):
        """두 방향을 넓게 본 것. 가는 가닥을 한 바퀴 돌아 평균 내면 방향이 서로 지워지고 우연한 쪽만 남아 가닥이 나사처럼 비틀린다.
        평균의 길이가 줄지 않는 데까지만 넓게 본다"""
        a, b, x, y, done = want, nn, want, nn, 0
        for stop in (times // 64, times // 16, times // 4, times):
            for _ in range(stop - done):
                x, y = ((q + net.sum(q)) / (1 + net.count[:, None]) for q in (x, y))
            done = stop
            k = ((torch.minimum(x.norm(dim=1), y.norm(dim=1)) - TURN[0]) / (TURN[1] - TURN[0])).clamp(0, 1)[:, None]
            a, b = torch.lerp(a, F.normalize(x, dim=1), k), torch.lerp(b, F.normalize(y, dim=1), k)
        return F.normalize(a, dim=1), F.normalize(b, dim=1)

    @staticmethod
    def solve(base, goal, sure, net, axis, held, lo, x, soft=0.02, most=600):
        """변마다 목표 법선과 직각 + 사진으로 잰 자리(축 방향) + 처음 자리. 켤레 기울기법"""
        a, b = net.a1, net.b1
        base, goal, sure, axis, held = (q.double() for q in (base, goal, sure, axis, held))
        n = F.normalize(goal[a] + goal[b], dim=1)
        w = ((sure[a] + sure[b]) / 2 + 0.02) * ((goal[a] * goal[b]).sum(1) > 0.2)

        def pull(s):
            return torch.zeros_like(base).index_add_(0, a, s).index_add_(0, b, -s)

        def A(x):
            d = x[a] - x[b]
            return pull((w * (n * d).sum(1))[:, None] * n + soft * d) + lo * x + (held * (axis * x).sum(1))[:, None] * axis

        rhs = pull(soft * (base[a] - base[b])) + lo * base + (held * (axis * base).sum(1))[:, None] * axis
        stop = 1e-9 * float(((rhs - A(base)) ** 2).sum())
        r = rhs - A(x)
        p, rr = r.clone(), (r * r).sum()
        for _ in range(most):
            if float(rr) <= stop:
                break
            q = A(p)
            k = rr / (p * q).sum()
            x, r = x + k * p, r - k * q
            now = (r * r).sum()
            p, rr = r + now / rr * p, now
        return x


# ---------- 확인된 표면 ----------
def confirmed(eyes, fulls, v, f, net):
    """사진에서 물체로 똑똑히 보인 꼭짓점. 조각조각 떨어진 것은 뺀다"""
    N, nn = len(v), normals(v, f)
    good, empty, unknown = (torch.zeros(N, device=D) for _ in range(3))
    for i in range(len(eyes.names)):
        h, w = fulls[i].shape
        p, _, facing, seen, _ = visible(eyes, i, v, nn, f, w, h, 0.003, 0.2)
        k = torch.from_numpy(fulls[i]).to(D)[p[:, 1].clamp(0, h - 1).long(), p[:, 0].clamp(0, w - 1).long()]
        seen &= facing > 0.1
        good += seen & (k == 255)
        empty += seen & (k > 0) & (k < 255)
        unknown += seen & (k == 0)
    keep = (good >= 2) & (empty * 3 <= good) & (unknown <= good * 2)
    label = torch.where(keep, torch.arange(N, device=D), N)
    a, b = net.a[keep[net.a] & keep[net.b]], net.b[keep[net.a] & keep[net.b]]
    while True:  # 이웃의 가장 작은 번호를 물려받기 (한 번에 두 배씩 건너뛴다)
        new = label.scatter_reduce(0, a, label[b], "amin")
        new[keep] = torch.minimum(new[keep], new[new[keep]])
        if torch.equal(new, label):
            break
        label = new
    size = torch.bincount(label[keep], minlength=N + 1)
    keep &= size[label] >= 0.01 * size[:N].max()
    # 이어진 곳은 한 장에만 보여도 남기고, 가장자리를 돌아 조금 더 남긴다. 없으면 이어 닫을 때 턱 끝이 깎이고 목과 막처럼 붙는다
    for reach, room in ((0.02, (good >= 1) & (empty == 0)), (0.003, empty == 0)):
        for _ in range(int(reach / edge_length(v, net))):
            keep |= (net.sum(keep.float()) > 0) & room
    return keep, nn


def near_points(v, X, cell):
    """점 X에서 대략 cell 안에 있나"""
    lo = torch.minimum(v.amin(0), X.amin(0)) - 2 * cell
    M = int(((torch.maximum(v.amax(0), X.amax(0)) - lo) / cell).max()) + 3
    key = lambda q: (((q[:, 0] * M) + q[:, 1]) * M) + q[:, 2]
    o = torch.arange(-1, 2, device=D)
    around = torch.cartesian_prod(o, o, o)
    on = torch.unique(key((((X - lo) / cell).long()[:, None] + around[None]).view(-1, 3)))
    k = key(((v - lo) / cell).long())
    return on[torch.searchsorted(on, k).clamp(max=len(on) - 1)] == k


def film(v, net, fixed, most=3000):
    """fixed가 아닌 꼭짓점을 이웃의 가운데로: 가장자리에 팽팽하게 친 막"""
    free = (~fixed).double()[:, None]
    x = v.double()
    count = net.count.double()[:, None]
    A = lambda y: free * (count * y - net.sum(y))
    r = -A(x)
    p, rr = r.clone(), (r * r).sum()
    stop = 1e-10 * float(rr)
    for _ in range(most):
        if float(rr) <= stop:
            break
        q = A(p)
        k = rr / (p * q).sum()
        x, r = x + k * p, r - k * q
        now = (r * r).sum()
        p, rr = r + now / rr * p, now
    return x.float()


# ---------- 노출 맞추기 ----------
def field(X, value, size=48, wide=4.0):
    """점마다의 값을 공간에서 천천히 바뀌는 값으로 → 자리를 넣으면 값을 주는 함수"""
    lo, hi = X.amin(0), X.amax(0)
    span = float((hi - lo).max()) * 1.1
    lo = (lo + hi - span) / 2
    cell = ((X - lo) / span * size).long()
    key = (cell[:, 2] * size + cell[:, 1]) * size + cell[:, 0]
    grid = torch.stack([torch.zeros(size ** 3, device=D).index_add_(0, key, x) for x in (value, torch.ones_like(value))]).view(2, 1, size, size, size)
    k = torch.exp(-torch.arange(-3 * wide, 3 * wide + 1, device=D) ** 2 / (2 * wide * wide))
    for shape in ((-1, 1, 1), (1, -1, 1), (1, 1, -1)):
        grid = F.conv3d(grid, k.view(1, 1, *shape), padding=tuple(len(k) // 2 if s < 0 else 0 for s in shape))
    grid = (grid[:1] / grid[1:].clamp_min(1e-9))
    return lambda x: F.grid_sample(grid, ((x - lo) / span * 2 - 1).view(1, 1, 1, -1, 3), align_corners=False, padding_mode="border").view(x.shape[:-1])


def tones(eyes, request, insides, v, f, net):
    """폰은 사진마다 노출을 바꾼다. 같은 표면을 본 밝기끼리 견줘 사진마다 곡선을 하나씩 구하고
    (로그 밝기에서 사진 = 높이 + 기울기 x 표면), 서로 맞춘 사진을 새로 쓴다 → 꼭짓점 색 (0~255), 사진마다 믿을 정도.
    픽셀마다 세 채널에 같은 비율을 곱해 색깔은 사진 그대로 둔다. 채널마다 따로 맞추면 하얗게 넘친 빨강이 깎여 하얀 곳이 초록빛이 된다"""
    n, N, nn = len(eyes.names), len(v), normals(v, f)
    read = lambda name, how: imread(f"{request['views']}/{name}", how)
    with ThreadPoolExecutor(8) as pool:
        small = list(pool.map(lambda name: read(name, cv2.IMREAD_REDUCED_COLOR_4)[..., ::-1].copy(), eyes.names))
    y, w, places, white, whole = torch.zeros(n, N, 3, device=D), torch.zeros(n, N, device=D), [], 0.0, 0.0
    for i, a in enumerate(small):
        h, wide = insides[i].shape
        p, _, facing, seen, deep = visible(eyes, i, v, nn, f, wide, h)
        inner = torch.from_numpy(cv2.erode(insides[i], np.ones((5, 5)))).to(D)[p[:, 1].clamp(0, h - 1).long(), p[:, 0].clamp(0, wide - 1).long()]
        g = torch.stack([p[:, 0] / wide * 2 - 1, p[:, 1] / h * 2 - 1], -1)[None, None]
        c = F.grid_sample(f32(a).permute(2, 0, 1)[None], g, align_corners=False)[0, :, 0].T
        good = seen & (facing > 0.3) & (inner > 0)
        y[i] = torch.log(c.clamp_min(1) / 255)
        w[i] = torch.where(good, facing ** 2, torch.zeros_like(facing))
        white, whole = white + float(w[i][c.amax(1) >= 250].sum()), whole + float(w[i].sum())
        w[i] *= (c.amin(1) > 6) & (c.amax(1) < 250)
        places.append(deep[4::8, 4::8].cpu())  # 드문드문한 깊이: 사진의 픽셀이 물체의 어디인지
    pick = torch.nonzero((w > 0).sum(0) >= 3)[:, 0]
    pick = pick[:: max(1, len(pick) // 60000)]
    gray = f32([0.299, 0.587, 0.114])
    light = torch.log((torch.exp(y) * gray).sum(-1))
    b, g = torch.zeros(n, device=D), torch.ones(n, device=D)
    if len(pick) > 500:
        Y, W = light[:, pick], w[:, pick]
        soft = torch.ones_like(Y)
        for _ in range(40):
            k = W * soft
            a = (k * g[:, None] * (Y - b[:, None])).sum(0) / (k * g[:, None] ** 2).sum(0).clamp_min(1e-6)
            soft = 1 / (1 + ((Y - b[:, None] - g[:, None] * a) / 0.12) ** 2)
            total = k.sum(1).clamp_min(1e-6)
            ma, my = (k * a).sum(1) / total, (k * Y).sum(1) / total
            g = ((k * (a - ma[:, None]) * (Y - my[:, None])).sum(1) + 0.02 * total) / ((k * (a - ma[:, None]) ** 2).sum(1) + 0.02 * total)
            g = g.clamp(0.5, 2)
            few = (W > 0).sum(1) < 200
            g = g / g[~few].median()  # 기준은 가운데 사진의 밝기
            b = my - g * ma
            b = b - g * ((b + g * ma)[~few].median() - ma[~few].median())
            b[few], g[few] = 0, 1
    x = y + ((light - b[:, None]) / g[:, None] - light)[..., None]
    k = w[..., None].expand_as(x)
    for _ in range(4):
        mean = (k * x).sum(0) / k.sum(0).clamp_min(1e-6)
        k = w[..., None] / (1 + ((x - mean) / 0.12) ** 2)
    # 밝은 쪽을 찍은 사진은 어둡게, 그늘 쪽 사진은 밝게 찍힌다. 모두 한 밝기로 되돌리면 어디는 하얗게 날아가고 어디는 어둡다.
    # 그래서 자리마다 그곳을 본 사진들의 평균 밝기를 남긴다. 자리에 따라 천천히 바뀌니 사진의 경계는 드러나지 않는다
    seen = w.sum(0) > 0
    around = field(v[seen], torch.log((w * torch.exp(b)[:, None]).sum(0) / w.sum(0).clamp_min(1e-6))[seen])
    mean = torch.exp(mean + around(v)[:, None])
    # 사진에서 하얗게 넘친 넓이만큼은 하얗게 둔다. 다 살리려고 누르면 하얀 옷이 칙칙해진다
    keep = min(0.998, 1 - white / max(whole, 1e-6))
    top, knee = float(mean[seen].amax(1).kthvalue(max(1, int(keep * int(seen.sum())))).values), 0.75

    def shoulder(q):  # 그래도 넘치는 밝은 곳은 눌러 담는다. 가장 밝은 채널로 정한 만큼 세 채널을 함께 눌러 색깔을 지킨다
        high = q.amax(-1, keepdim=True).clamp_min(1e-6)
        u, m = (high - knee) / max(top - knee, 0.01), max(1.0, (top - knee) / (0.97 - knee))
        return (q * torch.where((high > knee) & (m > 1), (knee + (0.97 - knee) * m * u / (1 + (m - 1) * u)) / high, torch.ones_like(high))).clamp(0, 1) * 255

    def develop(i, a):
        z = places[i].to(D)
        h, wide = z.shape
        W, H = eyes.wh[i]
        r, q = torch.meshgrid((torch.arange(h, device=D) * 8 + 4.5) * 2, (torch.arange(wide, device=D) * 8 + 4.5) * 2, indexing="ij")
        ray = torch.stack([(q - eyes.c[i, 0]) / eyes.f[i], (r - eyes.c[i, 1]) / eyes.f[i], torch.ones_like(q)], -1)
        on = (z < 1e8).float()
        X = (ray * (z * on)[..., None] - f32(eyes.t[i])) @ f32(eyes.R[i])
        gain, on = (around(X.float()) * on)[None, None], on[None, None]
        k = torch.exp(-torch.arange(-6, 7, device=D, dtype=torch.float32) ** 2 / 18)
        blur = lambda t: F.conv2d(F.conv2d(t, k.view(1, 1, 1, -1), padding=(0, 6)), k.view(1, 1, -1, 1), padding=(6, 0))
        gain = blur(gain) / blur(on).clamp_min(1e-6)
        gain = torch.exp(F.interpolate(gain, (H, W), mode="bilinear", align_corners=False)[0, 0])
        a = torch.from_numpy(a).to(D).float() / 255
        dim = torch.log((a * gray.flip(0)).sum(-1).clamp_min(1 / 255))
        return shoulder(a * (torch.exp((dim - b[i]) / g[i] - dim) * gain)[..., None]).round().byte().cpu().numpy()

    def write(name, a):
        os.makedirs(os.path.dirname(f"{request['photos']}/{name}"), exist_ok=True)
        cv2.imencode(".jpg", a, [cv2.IMWRITE_JPEG_QUALITY, 97])[1].tofile(f"{request['photos']}/{name}")

    with ThreadPoolExecutor(8) as pool:
        for first in range(0, n, 8):
            some = range(first, min(n, first + 8))
            list(pool.map(write, [eyes.names[i] for i in some], [develop(i, a) for i, a in zip(some, pool.map(lambda i: read(eyes.names[i], cv2.IMREAD_COLOR), some))]))
    return film(shoulder(mean) * seen[:, None], net, seen).clamp(0, 255), torch.exp(b).clamp(max=1)


# ---------- 하는 일 ----------
def load(request):
    eyes = Eyes(request["sparse"])
    eyes.f0, eyes.c0 = eyes.f.copy(), eyes.c.copy()

    def one(k):
        name = eyes.names[k]
        photo = imread(f"{request['views']}/{name}", cv2.IMREAD_GRAYSCALE)
        full = imread(f"{request['masks']}/{name}.png", cv2.IMREAD_GRAYSCALE)
        w, h = photo.shape[1] // 2, photo.shape[0] // 2
        full = cv2.resize(full, (w, h), interpolation=cv2.INTER_NEAREST)
        solid = (full == 255).astype(np.uint8)
        return photo, full, solid, cv2.erode(solid, np.ones((5, 5)))

    with ThreadPoolExecutor(8) as pool:
        got = list(pool.map(one, range(len(eyes.names))))
    return eyes, *[[g[k] for g in got] for k in range(4)]


def fit(request, tell):
    eyes, photos, fulls, solids, insides = load(request)
    v, f, raw = read_ply(request["mesh"])
    rgb = np.stack([raw[k] for k in ("red", "green", "blue")], -1) if "red" in raw.dtype.names else np.full((len(v), 3), 180, np.uint8)
    v, f, rgb = f32(v), torch.as_tensor(f, device=D), f32(rgb)
    net = Net(f, len(v))
    pile, rims = Pile(photos), Rims(fulls)
    over = Overlay(eyes, photos, solids, 2600)
    before, home = [], v
    for r, levels in enumerate((((2, 0.010, 25, 3), (1, 0.004, 21, 4), (0, 0.0018, 19, 5)), ((1, 0.005, 21, 4), (0, 0.0018, 19, 5)))):
        tell("찍은 자리를 더 정밀하게 맞추는 중")
        old = eyes.copy()
        moved = over.settle(v, f, (10, 6)[r])
        if moved is None or not all(np.isfinite(x).all() for x in (eyes.R, eyes.t, eyes.f, eyes.c)) or np.abs(np.log(eyes.f / eyes.f0)).max() > 0.1:
            eyes.__dict__.update(old.__dict__)  # 겹쳐 잴 무늬가 없으면 처음 자리 그대로
        before.append(moved)
        tell("사진에 맞춰 모양을 고치는 중")
        v, held = fit_photos(eyes, pile, insides, rims, v, f, net, levels, home)
    del over
    torch.cuda.empty_cache()
    tell("표면의 결을 살리는 중")
    while edge_length(v, net) > FINE and len(v) < 400_000:
        v, f, rgb, held = split(v, f, rgb, held)
        net = Net(f, len(v))
    v = Grain(request, eyes).lay(eyes, v, f, net, held)
    tell("사진으로 확인된 표면을 고르는 중")
    keep, nn = confirmed(eyes, fulls, v, f, net)
    write_ply(request["points"], v[keep].cpu().numpy(), None, rgb[keep].round().byte().cpu().numpy(), nn[keep].cpu().numpy())
    write_ply(request["out"], v.cpu().numpy(), f.cpu().numpy(), rgb.round().byte().cpu().numpy())
    cams = [{"name": n, "R": eyes.R[i].reshape(-1).tolist(), "t": eyes.t[i].tolist(), "f": float(eyes.f[i]), "c": eyes.c[i].tolist()} for i, n in enumerate(eyes.names)]
    json.dump(cams, open(request["cameras"], "w", encoding="utf-8"))
    return {"vertices": len(v), "points": int(keep.sum()), "off": before}


def skin(request, tell):
    eyes, photos, fulls, solids, insides = load(request)
    for i, cam in enumerate(json.load(open(request["cameras"], encoding="utf-8"))):
        eyes.R[i], eyes.t[i], eyes.f[i], eyes.c[i] = np.array(cam["R"]).reshape(3, 3), cam["t"], cam["f"], cam["c"]
    v, f, _ = read_ply(request["mesh"])
    X = f32(read_ply(request["points"])[0])
    v, f = f32(v), torch.as_tensor(f, device=D)
    net = Net(f, len(v))
    tell("못 본 곳을 메우는 중")
    fixed = near_points(v, X, 0.0025)
    v = film(v, net, fixed)
    tell("표면의 결을 살리는 중")
    held = torch.zeros(len(v), device=D)
    if request.get("again", True):
        offs, cost, trust, nn = measure(eyes, Pile(photos, 1), insides, v, f, net, 0, 0.0018, 19, 5)
        u, w = shift(offs, cost, trust, net, 0.0018, 5.0, 30, folds(eyes, v, f, nn, v, Rims(fulls).pull(eyes, v, f, nn)))
        v = v + nn * u[:, None]
        for _ in range(8):
            w = (w + net.sum(w)) / (1 + net.count)
        held = (w / 0.1).clamp(max=1)
    v = Grain(request, eyes).lay(eyes, v, f, net, held, 1)
    tell("사진끼리 밝기를 맞추는 중")
    rgb, trust = tones(eyes, request, insides, v, f, net)
    write_ply(request["out"], v.cpu().numpy(), f.cpu().numpy(), rgb.round().byte().cpu().numpy())
    cams = json.load(open(request["cameras"], encoding="utf-8"))
    for cam, w in zip(cams, trust.tolist()):
        cam["weight"] = w  # 어두운 사진은 밝히면 거칠어지니 덜 쓴다
    json.dump(cams, open(request["cameras"], "w", encoding="utf-8"))
    return {"vertices": len(v), "film": float((~fixed).float().mean())}


def main():
    request = json.load(open(sys.argv[1], encoding="utf-8"))
    steps, at, start = {"fit": 7, "skin": 4}[request["step"]], [0], time.time()

    def tell(what):
        at[0] += 1
        print(f"{at[0]}/{steps} {what} ({time.time() - start:.1f}초)", flush=True)

    result = {"fit": fit, "skin": skin}[request["step"]](request, tell)
    print(json.dumps({**result, "seconds": time.time() - start, "memory": torch.cuda.max_memory_reserved() / 2 ** 30}))


if __name__ == "__main__":
    main()
