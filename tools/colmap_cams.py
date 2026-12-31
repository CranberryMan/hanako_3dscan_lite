"""COLMAP sparse 모델(images.bin, cameras.bin)에서 카메라를 읽어 JSON으로 출력한다.

앱 뷰어의 renderCamera(cam)에 그대로 넣을 수 있는 형식:
  {"name", "R": cam_from_world 행 우선 9개, "t": 3개, "fx", "fy", "cx", "cy", "w", "h", "model"}
사용: python -I colmap_cams.py <sparse/0> [이름 부분 문자열 ...] > cams.json
"""
import json
import struct
import sys

import numpy as np

# COLMAP 카메라 모델 id → (이름, 매개변수 수)
MODELS = {0: ("SIMPLE_PINHOLE", 3), 1: ("PINHOLE", 4), 2: ("SIMPLE_RADIAL", 4), 3: ("RADIAL", 5), 4: ("OPENCV", 8),
          5: ("OPENCV_FISHEYE", 8), 6: ("FULL_OPENCV", 12), 7: ("FOV", 5), 8: ("SIMPLE_RADIAL_FISHEYE", 4),
          9: ("RADIAL_FISHEYE", 5), 10: ("THIN_PRISM_FISHEYE", 12), 11: ("RAD_TAN_THIN_PRISM_FISHEYE", 16)}


def read_cameras(path):
    cams = {}
    with open(path, "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        for _ in range(n):
            cid, model, w, h = struct.unpack("<iiQQ", f.read(24))
            name, np_ = MODELS[model]
            params = struct.unpack(f"<{np_}d", f.read(8 * np_))
            cams[cid] = (name, w, h, params)
    return cams


def read_images(path):
    imgs = []
    with open(path, "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        for _ in range(n):
            iid = struct.unpack("<i", f.read(4))[0]
            qw, qx, qy, qz, tx, ty, tz = struct.unpack("<7d", f.read(56))
            cid = struct.unpack("<i", f.read(4))[0]
            name = b""
            while (c := f.read(1)) != b"\0":
                name += c
            npts = struct.unpack("<Q", f.read(8))[0]
            f.seek(24 * npts, 1)
            imgs.append((iid, name.decode("utf-8"), np.array([qw, qx, qy, qz]), np.array([tx, ty, tz]), cid))
    return imgs


def quat_to_R(q):
    w, x, y, z = q / np.linalg.norm(q)
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
                     [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
                     [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]])


def load(sparse):
    cams = read_cameras(f"{sparse}/cameras.bin")
    out = []
    for iid, name, q, t, cid in read_images(f"{sparse}/images.bin"):
        model, w, h, p = cams[cid]
        if model in ("SIMPLE_PINHOLE", "SIMPLE_RADIAL", "RADIAL", "SIMPLE_RADIAL_FISHEYE", "RADIAL_FISHEYE", "FOV"):
            fx = fy = p[0]; cx, cy = p[1], p[2]
        else:
            fx, fy, cx, cy = p[0], p[1], p[2], p[3]
        out.append({"name": name, "R": quat_to_R(q).reshape(-1).tolist(), "t": t.tolist(), "fx": fx, "fy": fy,
                    "cx": cx, "cy": cy, "w": w, "h": h, "model": model, "params": list(p)})
    return out


if __name__ == "__main__":
    allc = load(sys.argv[1])
    keys = sys.argv[2:]
    if keys:
        allc = [c for c in allc if any(k in c["name"] for k in keys)]
    json.dump(sorted(allc, key=lambda c: c["name"]), sys.stdout)
