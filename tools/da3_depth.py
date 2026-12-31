"""Depth Anything 3 (DA3)로 데이터셋 사진마다 깊이를 구해 Spirula 깊이 지도로 쓴다 (정확도 3단계, 2026-12-15).

- 사진 묶음(연속 프레임 몇 개 × 10뷰)을 한 번에 넣는다. 자세 입력(기본)은 DA3가 안에서 Umeyama로 맞추는데,
  한 프레임의 10뷰는 중심이 같아 "Degenerate covariance"로 실패한다 → 한 프레임씩 돌릴 때는 --no-pose (2026-12-15 실제 실행).
  자세 입력을 쓰려면 프레임 3개 이상을 한 묶음으로(메모리가 더 든다).
- 축척: 사진마다 그 사진에서 관측된 SfM 점의 깊이와 DA3 깊이의 중앙값 비로 맞춘다 (DA3 자체 정렬은 한 프레임 안의 뷰들이
  거의 같은 위치라 불안정할 수 있어서). 관측점이 20개 미만인 사진은 같은 프레임 다른 뷰의 중앙값을 쓴다. 맞춘 뒤 관측점과의 상대 오차 중앙값을 함께 기록한다.
- 출력: <out>/<뷰>/<프레임>.png 16비트, 값 × da3_stats.json의 depthUnit = 장면 단위 Z 깊이, 0 = 없음
- 통계: <out>/da3_stats.json
- --around: 물체 하나를 빙 둘러 찍은 사진 (물체 모드). 자세를 넣고, 가까운 자리끼리 이어 비디오 메모리에 들어가는 만큼 한 묶음으로 계산한다
- --resume: 도중에 꺼졌을 때 끝낸 프레임을 건너뛴다. 끝낸 사진은 <out>/part.jsonl에 한 줄씩 적고, 그림은 임시 이름으로 쓴 뒤 바꿔 넣는다

사용: .venv_ai\\Scripts\\python.exe -I da3_depth.py <데이터셋(images, masks, sparse/0)> <출력 폴더> [--frames-per-chunk 2] [--res 504]
"""
import argparse
import functools
import json
import os
import struct
import sys
import time

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from colmap_cams import MODELS, quat_to_R, read_cameras  # noqa: E402


def read_images_obs(path):
    """images.bin → [(name, q, t, cam_id, xys(N,2), pids(N))]"""
    out = []
    with open(path, "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        for _ in range(n):
            f.read(4)
            q = np.array(struct.unpack("<4d", f.read(32)))
            t = np.array(struct.unpack("<3d", f.read(24)))
            cid = struct.unpack("<i", f.read(4))[0]
            name = b""
            while (c := f.read(1)) != b"\0":
                name += c
            npts = struct.unpack("<Q", f.read(8))[0]
            raw = np.frombuffer(f.read(24 * npts), dtype=np.dtype([("x", "<f8"), ("y", "<f8"), ("id", "<i8")]))
            out.append((name.decode(), q, t, cid, np.stack([raw["x"], raw["y"]], 1), raw["id"].copy()))
    return out


def read_points(path):
    pts = {}
    with open(path, "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        for _ in range(n):
            pid = struct.unpack("<Q", f.read(8))[0]
            xyz = struct.unpack("<3d", f.read(24))
            f.read(3 + 8)
            tl = struct.unpack("<Q", f.read(8))[0]
            f.seek(8 * tl, 1)
            pts[pid] = xyz
    return pts


def choose_depth_unit(imgs, pts):
    """Select a single scale for the scene from positive SfM camera depths."""
    samples = []
    for _, q, t, _, _, ids in imgs:
        ids = ids[ids >= 0]
        xyz = [pts[i] for i in ids[::max(1, len(ids) // 512)] if i in pts]
        if xyz:
            z = np.array(xyz) @ quat_to_R(q)[2] + t[2]
            samples.extend(z[np.isfinite(z) & (z > 0)])
    return max(1e-4, float(np.percentile(samples, 99.9)) * 1.25 / 65535) if samples else 1e-4


def tour(centers):
    """가까운 자리끼리 이어 도는 순서"""
    left, order = set(range(1, len(centers))), [0]
    while left:
        order.append(min(left, key=lambda k: np.linalg.norm(centers[k] - centers[order[-1]])))
        left.remove(order[-1])
    return order


def encode_depth(d, unit):
    valid = np.isfinite(d) & (d > 0) & (d <= 65535 * unit)
    encoded = np.zeros_like(d, dtype=np.uint16)
    encoded[valid] = np.clip(np.rint(d[valid] / unit), 1, 65535).astype(np.uint16)
    return encoded


KEEP_GB = 5.5  # 한 프레임(10장)에 실제로 드는 것은 약 4.8 GB


def shrink(torch, name, no_pose):
    """PC 메모리에 올리고 비디오 메모리를 적게 쓰게 바꾼다 (한 프레임 10장에 약 14 → 5.5 GB).
    깊이는 그림 한 눈금(0.02%) 안에서 같다 (2026-12-24). 나눠 주는 판의 모델 파일도 이렇게 줄여 담는다 (make_package.py.
    물체 모드가 자세를 넣으므로 자세 입력은 남긴다).

    - 몸통은 늘 bf16으로 계산하면서 가중치는 fp32로 들고 있다 → PC 메모리에서 bf16으로 바꾼 뒤에 올린다
    - 쓰지 않는 부분(스플랫 만들기, 자세를 넣지 않으면 자세 입력)은 버린다
    - 깊이를 그리는 마지막 층은 사진마다 따로 계산한다 → 8장이 아니라 1장씩 한다
    - 다 쓴 조각을 쥐고 있지 않게 한다. 다른 프로그램과 합쳐 카드를 넘기면 Windows가 시스템 메모리를 빌려 수십 배 느려진다"""
    from depth_anything_3.api import DepthAnything3
    from safetensors import safe_open

    # 0.9.0까지 나눠 준 묶음의 모델 파일에는 자세를 받는 부분이 없다. 그대로 읽으면 아무 값이나 채워져 조용히 틀린 깊이가 나온다
    file = os.path.join(name, "model.safetensors")
    if not no_pose and os.path.exists(file):
        with safe_open(file, "pt") as f:
            if not any(".cam_enc." in key for key in f.keys()):
                raise SystemExit("AI 깊이 모델 파일이 예전 것이라 물체를 만들 수 없습니다. 프로그램 묶음을 통째로 새로 받아 주세요.")
    model = DepthAnything3.from_pretrained(name).eval()
    main_net, metric_net = model.model.da3, model.model.da3_metric
    main_net.gs_head = main_net.gs_adapter = None
    if no_pose:
        main_net.cam_enc = None
    for net in (main_net, metric_net):
        if torch.cuda.is_bf16_supported():
            for m in net.backbone.modules():
                if isinstance(m, (torch.nn.Linear, torch.nn.Conv2d)):
                    m.to(torch.bfloat16)
        net.head.forward = functools.partial(net.head.forward, chunk_size=1)
    return model


def load(torch, name, no_pose):
    model = shrink(torch, name, no_pose).to("cuda")
    torch.cuda.set_per_process_memory_fraction(min(1.0, KEEP_GB * 2**30 / torch.cuda.get_device_properties(0).total_memory))
    return model


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dataset")
    ap.add_argument("out")
    ap.add_argument("--frames-per-chunk", type=int, default=2)
    ap.add_argument("--res", type=int, default=504)
    ap.add_argument("--model", default="depth-anything/DA3NESTED-GIANT-LARGE-1.1")
    ap.add_argument("--no-pose", action="store_true", help="자세를 넣지 않는다 (비교용)")
    ap.add_argument("--resume", action="store_true", help="끝낸 프레임은 건너뛴다")
    ap.add_argument("--around", action="store_true", help="물체를 빙 둘러 찍은 사진")
    a = ap.parse_args()

    import torch

    sp = os.path.join(a.dataset, "sparse", "0")
    cams = read_cameras(os.path.join(sp, "cameras.bin"))
    pts = read_points(os.path.join(sp, "points3D.bin"))
    imgs = [im for im in read_images_obs(os.path.join(sp, "images.bin"))
            if os.path.exists(os.path.join(a.dataset, "images", im[0]))]
    frames = sorted({os.path.basename(im[0]).split(".")[0] for im in imgs})
    if a.around:
        by = {os.path.basename(im[0]).split(".")[0]: -quat_to_R(im[1]).T @ im[2] for im in imgs}
        frames = [frames[k] for k in tour([by[f] for f in frames])]
    print(f"사진 {len(imgs)}장, 프레임 {len(frames)}개", flush=True)

    model = load(torch, a.model, a.no_pose)
    print(f"모델 올림 · GPU {torch.cuda.memory_allocated() / 2**30:.1f} GB", flush=True)
    if a.around:  # 20장에 약 7.1 GB: 모델 2.5 GB + 한 장에 0.23 GB. 남은 메모리를 넘기면 Windows가 시스템 메모리를 빌려 수십 배 느려진다
        free, total = torch.cuda.mem_get_info()
        torch.cuda.set_per_process_memory_fraction(min(1.0, max(KEEP_GB * 2**30, free + torch.cuda.memory_reserved() - 0.5 * 2**30) / total))
        a.frames_per_chunk = max(4, min(len(frames), int((free / 2**30 - 0.8) / 0.25)))
        count = -(-len(frames) // a.frames_per_chunk)
        a.frames_per_chunk = -(-len(frames) // count)  # 마지막 묶음만 작아지지 않게
    stats = {"model": a.model, "res": a.res, "pose": not a.no_pose, "images": {}}
    stats["depthUnit"] = choose_depth_unit(imgs, pts)
    t0 = time.time()
    all_scales = []
    os.makedirs(a.out, exist_ok=True)
    part, kept = os.path.join(a.out, "part.jsonl"), {}
    if a.resume and os.path.exists(part):
        for line in open(part, encoding="utf-8"):
            try:
                e = json.loads(line)
            except ValueError:  # 쓰다가 꺼진 줄
                continue
            if os.path.exists(os.path.join(a.out, os.path.splitext(e["name"])[0] + ".png")):
                kept[e["name"]] = {k: e[k] for k in ("scale", "sfmRelErr", "sfmPoints")}
    log = open(part, "a" if kept else "w", encoding="utf-8")
    if kept:
        log.write("\n")  # 앞줄이 끊겨 있어도 새 줄에서 시작한다
    ci = 0
    while ci < len(frames):
        size = a.frames_per_chunk
        fs = set(frames[ci:ci + size])
        chunk = [im for im in imgs if os.path.basename(im[0]).split(".")[0] in fs]
        if kept and all(im[0] in kept for im in chunk):
            for im in chunk:
                stats["images"][im[0]] = kept[im[0]]
                if kept[im[0]]["sfmPoints"] >= 20:
                    all_scales.append(kept[im[0]]["scale"])
            ci += size
            continue
        paths, ext, ixt = [], [], []
        for name, q, t, cid, _, _ in chunk:
            model_name, w, h, p = cams[cid]
            fx, fy, cx, cy = (p[0], p[0], p[1], p[2]) if model_name.startswith("SIMPLE") else (p[0], p[1], p[2], p[3])
            E = np.eye(4)
            E[:3, :3] = quat_to_R(q)
            E[:3, 3] = t
            ext.append(E)
            ixt.append(np.array([[fx, 0, cx], [0, fy, cy], [0, 0, 1]]))
            paths.append(os.path.join(a.dataset, "images", name))
        torch.manual_seed(0)  # 안에서 표본을 무작위로 뽑는다. 이어서 해도 한 번에 한 것과 같게
        pose = {} if a.no_pose else {"extrinsics": np.stack(ext).astype(np.float32), "intrinsics": np.stack(ixt).astype(np.float32)}
        try:
            pred = model.inference(paths, process_res=a.res, **pose)
        except torch.OutOfMemoryError:  # 정해 둔 양으로 모자라면 제한 없이 한 번 더
            torch.cuda.empty_cache()
            if a.around and size > 4:  # 여러 장이 한 묶음이면 묶음을 줄인다
                a.frames_per_chunk = max(4, size // 2)
                continue
            torch.cuda.set_per_process_memory_fraction(1.0)
            pred = model.inference(paths, process_res=a.res, **pose)
        depth = np.asarray(pred.depth)  # (N, h, w)
        conf = np.asarray(pred.conf) if getattr(pred, "conf", None) is not None else None
        per = []
        for k, (name, q, t, cid, xys, pids) in enumerate(chunk):
            _, w, h, _ = cams[cid]
            d = depth[k].astype(np.float32)
            dh, dw = d.shape
            # 관측된 SfM 점으로 축척
            R = quat_to_R(q)
            ok = pids >= 0
            sc_list = []
            for (x, y), pid in zip(xys[ok], pids[ok]):
                X = pts.get(int(pid))
                if X is None:
                    continue
                z = (R @ np.array(X) + t)[2]
                u, v = int(x * dw / w), int(y * dh / h)
                if z > 0 and 0 <= u < dw and 0 <= v < dh and d[v, u] > 0:
                    sc_list.append((z, d[v, u]))
            if len(sc_list) >= 20:
                zs = np.array(sc_list)
                s = float(np.median(zs[:, 0] / zs[:, 1]))
                err = float(np.median(np.abs(zs[:, 1] * s - zs[:, 0]) / zs[:, 0]))
            else:
                s, err = None, float("nan")  # 점이 모자라면 같은 프레임 다른 뷰의 중앙값 (아래에서)
            per.append((k, name, cid, d, s, err, len(sc_list)))
        good = [p[4] for p in per if p[4] is not None]
        for k, name, cid, d, s, err, npts in per:
            if s is None:
                s = float(np.median(good)) if good else (float(np.median(all_scales)) if all_scales else 1.0)
            else:
                all_scales.append(s)
            dh, dw = d.shape
            d *= s
            mpath = os.path.join(a.dataset, "masks", name + ".png")
            if os.path.exists(mpath):
                # 255만 쓴다. 앱은 하늘을 200(메시: 비어 있어야 하는 곳)이나 254(스플랫)로 적는다
                m = np.asarray(Image.open(mpath).convert("L").resize((dw, dh), Image.NEAREST)) == 255
                d[~m] = 0
            if a.around:  # 뒤에 무엇이 보이는지로 빈 곳을 가리므로 먼 배경도 버리지 않는다
                d = np.minimum(d, 65535 * stats["depthUnit"])
            elif conf is not None:
                c = conf[k]
                d[c < np.percentile(c, 10)] = 0
            v16 = encode_depth(d, stats["depthUnit"])
            o = os.path.join(a.out, os.path.splitext(name)[0] + ".png")
            os.makedirs(os.path.dirname(o), exist_ok=True)
            Image.fromarray(v16).save(o + ".tmp", format="PNG")
            os.replace(o + ".tmp", o)
            # NaN은 JSON이 아니라서(앱의 C++ 파서가 못 읽음) 오차가 없으면 null로 쓴다
            stats["images"][name] = {"scale": s, "sfmRelErr": err if err == err else None, "sfmPoints": npts}
            log.write(json.dumps({"name": name, **stats["images"][name]}, ensure_ascii=False) + "\n")
        log.flush()
        ci += size
        done = min(ci, len(frames))
        print(f"{done}/{len(frames)} 프레임 · {time.time() - t0:.0f}초", flush=True)
    errs = [v["sfmRelErr"] for v in stats["images"].values() if v["sfmRelErr"] is not None]
    stats["medianSfmRelErr"] = float(np.median(errs)) if errs else None
    stats["seconds"] = time.time() - t0
    log.close()
    with open(os.path.join(a.out, "da3_stats.json"), "w", encoding="utf-8") as f:
        json.dump(stats, f, ensure_ascii=False, indent=1, allow_nan=False)
    os.remove(part)
    print(f"완료 · 비디오 메모리 최대 {torch.cuda.max_memory_reserved() / 2**30:.1f} GB", flush=True)


if __name__ == "__main__":
    main()
