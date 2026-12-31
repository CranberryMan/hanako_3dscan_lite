"""물체 모드: 사진마다 물체의 마스크를 만든다 (SAM 2.1).

사진을 가까운 자리끼리 늘어놓고 영상처럼 따라간 뒤, 사진마다 물체 둘레만 확대해 한 번 더 딴다
(사진 전체를 1024픽셀로 줄여 보는 첫 번째로는 머리카락 사이 같은 좁은 틈이 메워진다).

사용자가 누른 점은 그 자리의 조각을 따로 고르고 따로 따라가서 물체에 더하거나 뺀다.
SAM 2는 이미 고른 물체에 점 하나를 더하면 그 둘레의 몇 픽셀만 바꾼다 (2026-12-26, 받침을 눌러도 들어오지 않았다).

사용: python -I object_mask.py <요청.json>
요청: {"photos": "<02_views/photo>", "names": ["0001", ...],   # 가까운 자리끼리 늘어놓은 순서
       "out": "<출력 폴더>", "sam2": "<sam2 소스 폴더>", "checkpoint": "<sam2.1_hiera_large.pt>",
       "start": [{"photo", "x", "y"}, ...],            # 앱이 찾은 물체 위의 점 (모두 같은 사진). 없으면 사용자의 점에서 시작한다
       "points": [{"photo", "x", "y", "add"}, ...]}    # 사용자가 누른 점, 누른 순서대로. add = 물체이면 true, 아니면 false
  x, y는 0~1 (사진 가로·세로 비율)
출력: <out>/<이름>.png (255 = 물체, 사진 크기), <out>/result.json {"photos": {이름: {"area"}}, "seconds"}
진행 표시: "N/M" 줄
"""
import json
import shutil
import sys
import time
from pathlib import Path

import cv2
import numpy as np

SIDE = 1024  # SAM 2가 보는 크기


def read(path, flag):
    image = cv2.imdecode(np.fromfile(path, np.uint8), flag)  # cv2.imread는 한글 경로를 못 연다
    if image is None:
        raise SystemExit(f"사진을 읽을 수 없음: {path}")
    return image


def deep_points(mask, most=6):
    """마스크 안쪽 깊은 곳의, 서로 떨어진 점들"""
    d = cv2.distanceTransform(np.pad(mask, 1).astype(np.uint8), cv2.DIST_L2, 5)[1:-1, 1:-1]
    yy, xx = np.ogrid[:mask.shape[0], :mask.shape[1]]
    out = []
    for _ in range(most):
        y, x = np.unravel_index(d.argmax(), d.shape)
        if d[y, x] < 3:
            break
        out.append((x, y))
        r = max(d[y, x] * 1.6, min(mask.shape) * 0.09)
        d[(yy - y) ** 2 + (xx - x) ** 2 < r * r] = 0
    return out


def join(mask, piece, add):
    """조각을 더하거나 뺀다. 따로 딴 것이라 맞닿은 곳에 남는 가는 틈과 띠도 정리한다"""
    r = max(1, round(max(mask.shape) / 500))
    disk = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * r + 1, 2 * r + 1))
    grow = lambda m, n=1: cv2.dilate(m.astype(np.uint8), disk, iterations=n) > 0
    if add:
        return mask | piece | (grow(mask) & grow(piece))
    rest = mask & ~piece
    return rest & (grow(cv2.erode(rest.astype(np.uint8), disk)) | ~grow(piece, 2))


class Tracker:
    def __init__(self, torch, model, single, photos, names, frames):
        self.torch, self.model, self.single, self.photos, self.names, self.frames = torch, model, single, photos, names, frames
        self.index = {n: i for i, n in enumerate(names)}
        self.device = model.device.type
        self.place = {}  # 이름 → (왼쪽, 위, 폭, 높이): 사진이 정사각형 안에 놓인 자리
        self.done, self.total = 0, 1
        # SAM 2는 그림을 1024×1024로 눌러 본다. 세로 사진과 가로 사진이 섞이면 물체가 서로 다르게 찌그러져서, 정사각형 가운데에 그대로 놓는다
        for i, n in enumerate(names):
            a = read(photos / (n + ".jpg"), cv2.IMREAD_COLOR)
            h, w = a.shape[:2]
            s = SIDE / max(h, w)
            sw, sh = round(w * s), round(h * s)
            x, y = (SIDE - sw) // 2, (SIDE - sh) // 2
            square = np.full((SIDE, SIDE, 3), 128, np.uint8)
            square[y:y + sh, x:x + sw] = cv2.resize(a, (sw, sh), interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)
            cv2.imencode(".jpg", square, [cv2.IMWRITE_JPEG_QUALITY, 95])[1].tofile(frames / f"{i:05d}.jpg")
            self.place[n] = (x, y, sw, sh)
        with self.fast():
            self.state = model.init_state(str(frames), offload_video_to_cpu=True)

    def fast(self):
        self.torch.set_grad_enabled(False)
        return self.torch.autocast(self.device, dtype=self.torch.bfloat16, enabled=self.device == "cuda")

    def step(self, n=1):
        self.done += n
        print(f"{self.done}/{self.total}", flush=True)

    def at(self, p):
        x, y, w, h = self.place[p["photo"]]
        return x + p["x"] * w, y + p["y"] * h

    def follow(self, name, points=None, labels=None, mask=None):
        """한 장에서 고른 것을 모든 사진으로 따라간다. 반환: 이름 → 마스크 (사진 크기)"""
        seen = {}
        with self.fast():
            self.model.reset_state(self.state)
            i = self.index[name]
            if mask is not None:
                self.model.add_new_mask(self.state, frame_idx=i, obj_id=1, mask=self.torch.from_numpy(mask))
            else:
                self.model.add_new_points_or_box(self.state, frame_idx=i, obj_id=1, points=np.array(points, np.float32), labels=np.array(labels, np.int32))
            for back in (False, True):
                for k, _, logits in self.model.propagate_in_video(self.state, reverse=back):
                    if k not in seen:
                        seen[k] = (logits[0, 0] > 0).cpu().numpy()
                        self.step()
        out = {}
        for k, n in enumerate(self.names):
            x, y, w, h = self.place[n]
            out[n] = self.refine(n, seen[k][y:y + h, x:x + w] if k in seen else np.zeros((h, w), bool))
            self.step()
        return out

    def refine(self, name, mask):
        """고른 것의 둘레만 확대해 다시 딴다"""
        a = read(self.photos / (name + ".jpg"), cv2.IMREAD_COLOR)
        h, w = a.shape[:2]
        m = cv2.resize(mask.astype(np.float32), (w, h), interpolation=cv2.INTER_LINEAR) > 0.5
        if m.sum() <= 200:
            return m
        ys, xs = np.where(m)
        s = min(int(max(np.ptp(xs), np.ptp(ys)) * 1.16) + 8, max(h, w))
        cx, cy = (xs.min() + xs.max()) // 2, (ys.min() + ys.max()) // 2
        x0, y0 = max(0, min(cx - s // 2, w - s)), max(0, min(cy - s // 2, h - s))
        x1, y1 = min(w, x0 + s), min(h, y0 + s)
        old = m[y0:y1, x0:x1]
        points = deep_points(old)
        if not points:
            return m
        yy, xx = np.where(old)
        own = dict(point_coords=np.array(points, np.float32), point_labels=np.ones(len(points), np.int32), box=np.array([xx.min(), yy.min(), xx.max(), yy.max()]),
                   multimask_output=False)
        with self.fast():
            self.single.set_image(np.ascontiguousarray(a[y0:y1, x0:x1, ::-1]))
            low = cv2.resize(old.astype(np.float32), (256, 256), interpolation=cv2.INTER_AREA) * 20 - 10
            _, _, low = self.single.predict(mask_input=low[None], **own)
            new = self.single.predict(mask_input=low, **own)[0][0] > 0
        if (new & old).sum() > 0.85 * (new | old).sum():  # 크게 달라졌으면 앞의 것을 믿는다
            m = np.zeros_like(m)
            m[y0:y1, x0:x1] = new
        return m

    def piece(self, p, have):
        """누른 자리의 조각 (1024 정사각형). have = 그 사진에서 지금까지 고른 물체"""
        x, y, w, h = self.place[p["photo"]]
        whole = np.zeros((SIDE, SIDE), bool)
        whole[y:y + h, x:x + w] = cv2.resize(have.astype(np.uint8), (w, h), interpolation=cv2.INTER_AREA) > 0
        px, py = self.at(p)
        with self.fast():
            self.single.set_image(np.ascontiguousarray(read(self.frames / f"{self.index[p['photo']]:05d}.jpg", cv2.IMREAD_COLOR)[:, :, ::-1]))
            masks, scores, _ = self.single.predict(point_coords=np.array([[px, py]], np.float32), point_labels=np.array([1], np.int32), multimask_output=True)
        masks = masks > 0
        # 점 하나로는 "그 부분"인지 "전체"인지 모른다: 뺄 때는 물체의 절반이 넘게 사라지는 것을, 더할 때는 사진을 거의 덮는 것을 고르지 않는다
        size = [(m & whole).sum() / max(1, whole.sum()) if not p["add"] else m.sum() / (w * h) for m in masks]
        fits = [k for k in range(len(masks)) if size[k] < 0.5 and masks[k][int(py), int(px)]]
        return masks[max(fits, key=lambda k: scores[k]) if fits else int(np.argmin(size))]


def main():
    req = json.load(open(sys.argv[1], encoding="utf-8"))
    sys.path.insert(0, req["sam2"])
    import torch
    from sam2.build_sam import build_sam2_video_predictor
    from sam2.sam2_image_predictor import SAM2ImagePredictor

    t0 = time.time()
    out, names = Path(req["out"]), req["names"]
    start = [p for p in req.get("start", []) if p["photo"] in names]
    points = [p for p in req.get("points", []) if p["photo"] in names]
    if not start and not any(p["add"] for p in points):
        raise SystemExit("물체를 가리키는 점이 없습니다. 사진에서 물체를 눌러 주세요.")
    model = build_sam2_video_predictor("configs/sam2.1/sam2.1_hiera_l.yaml", req["checkpoint"], device="cuda" if torch.cuda.is_available() else "cpu")
    out.mkdir(parents=True, exist_ok=True)
    frames = out / "_frames"
    shutil.rmtree(frames, ignore_errors=True)
    frames.mkdir()
    track = Tracker(torch, model, SAM2ImagePredictor(model), Path(req["photos"]), names, frames)
    track.total = 2 * len(names) * (1 + len(points))

    first = start or [p for p in points if p["photo"] == next(q["photo"] for q in points if q["add"])]
    masks = track.follow(first[0]["photo"], [track.at(p) for p in first], [int(p.get("add", True)) for p in first])
    for p in points:
        have = masks[p["photo"]]
        h, w = have.shape
        if have[min(h - 1, int(p["y"] * h)), min(w - 1, int(p["x"] * w))] == p["add"]:  # 이미 누른 대로다
            track.step(2 * len(names))
            continue
        pieces = track.follow(p["photo"], mask=track.piece(p, have))
        masks = {n: join(masks[n], pieces[n], p["add"]) for n in names}

    for n, m in masks.items():
        cv2.imencode(".png", m.astype(np.uint8) * 255)[1].tofile(out / (n + ".png"))
    del track
    shutil.rmtree(frames, ignore_errors=True)
    json.dump({"photos": {n: {"area": round(float(m.mean()), 5)} for n, m in masks.items()}, "seconds": round(time.time() - t0, 1)},
              open(out / "result.json", "w", encoding="utf-8"), ensure_ascii=False)


if __name__ == "__main__":
    main()
