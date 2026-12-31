"""원래 프로젝트(하나코의 포토그라메트리)에서 lite에 필요한 재료를 이 폴더로 복사해 온다. 원래 프로젝트는 읽기만 한다.

사용: python -B -X utf8 tools\\get_materials.py <원래 프로젝트 폴더>      (표준 라이브러리만 쓴다. Python 3.11이면 아무 것이나 된다)

한 번 해 두면 원래 프로젝트가 없어도 빌드되고 돌아간다. 이미 있는 파일은 건너뛰므로 여러 번 해도 된다.
  libs\\x64-windows\\   C++ 라이브러리. vcpkg로 만든 것이고, 무엇을 어떻게 만들었는지는 app\\vcpkg.json에 있다
  libs\\packages\\      NuGet 꾸러미 (판 번호는 app\\Directory.Build.props와 같게)
  python\\             AI 도구를 돌리는 Python 3.11과 꾸러미. 배포.cmd의 창도 이것으로 연다
  models\\             AI 모델
  third_party\\        SAM 2의 코드
  tools\\spirula\\      Spirula Studio
"""
import importlib.metadata
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# C++ 라이브러리(vcpkg로 만든 것)는 lite가 쓰는 것만 가져온다. 원래 프로젝트에는 360 영상 쪽에서 쓰는 것이 더 있다.
# 새 기능이 다른 라이브러리를 쓰게 되면 "확인할 수 없는 외부 기호" 오류가 난다. 그때 여기에 더하고 다시 돌린다
LIBS = """
colmap_controllers colmap_estimators colmap_estimators_solvers colmap_feature colmap_geometry colmap_math colmap_mvs colmap_optim colmap_poisson_recon
colmap_scene colmap_scene_types colmap_sensor colmap_sfm colmap_util colmap_util_cuda PoseLib
ceres glog gmp libz sqlite3 libcrypto libcurl OpenImageIO OpenImageIO_Util opencv_core4 opencv_imgcodecs4 opencv_imgproc4 avcodec avformat avutil swscale
""".split()
DLLS = """
ceres liblapack openblas libgfortran-5 libquadmath-0 libgcc_s_seh-1 libwinpthread-1 amd camd ccolamd colamd cholmod spqr suitesparseconfig
glog gflags gmp-10 sqlite3 libz bz2 liblzma zstd deflate libexpat yaml-cpp
OpenImageIO OpenImageIO_Util OpenColorIO_2_6 OpenEXR-3_5 OpenEXRCore-3_5 Iex-3_5 IlmThread-3_5 Imath-3_2 openjph.0.32 jpeg62 libpng16 tiff
opencv_core4 opencv_imgcodecs4 opencv_imgproc4 avcodec-63 avformat-63 avutil-61 swscale-10
""".split()
HEADERS = "boost ceres CGAL colmap eigen3 gflags glog gmp.h mpfr.h libavcodec libavformat libavutil libswscale nlohmann opencv4 zconf.h zlib.h".split()
# 라이선스 글. DLL이 되거나 안에 들어가는 것 모두 (pystring, minizip-ng, robin-map, fmt는 OpenColorIO와 OpenImageIO 안에 들어 있다)
NOTICES = """
boost-headers bzip2 ceres cgal colmap eigen3 expat ffmpeg fmt gflags glog gmp imath lapack-reference libdeflate libjpeg-turbo liblzma libpng minizip-ng
nlohmann-json openblas opencolorio opencv4 openexr openimageio openjph poselib pystring robin-map sqlite3 suitesparse-amd suitesparse-camd
suitesparse-ccolamd suitesparse-cholmod suitesparse-colamd suitesparse-config suitesparse-spqr tiff vcpkg-gfortran yaml-cpp zlib zstd
""".split()

NUGET = {  # 꾸러미마다 x64에서 쓰는 것만
    "Microsoft.AI.DirectML.1.15.4": ("bin/x64-win/DirectML.dll", "bin/x64-win/DirectML.lib", "bin/x64-win/DirectML.pdb", "build", "include"),
    "Microsoft.ML.OnnxRuntime.DirectML.1.24.4": ("build/native", "runtimes/win-x64"),
    "Microsoft.Web.WebView2.1.0.4370.26": ("build/native/include", "build/native/x64", "build/native/Microsoft.Web.WebView2.targets", "build/Common.targets", "build/wv2winrt.targets", "build/WebView2Rules.Project.xml"),
    "Microsoft.Windows.ImplementationLibrary.1.0.260126.7": ("build", "include", "natvis"),
}

# AI 도구 세 가지(da3_depth, object_mask, object_refine)를 돌리면서 실제로 불러온 꾸러미
PACKAGES = """
addict antlr4-python3-runtime anyio attrs backports.zstd brotli certifi charset-normalizer colorama cycler decorator depth-anything-3 e3nn einops
evo filelock fonttools h11 httpcore2 httpx2 huggingface_hub hydra-core idna ImageIO imageio-ffmpeg iopath ipython kiwisolver matplotlib moviepy
mpmath networkx numpy omegaconf opencv-python opt_einsum opt-einsum-fx packaging pillow plyfile portalocker proglog pycolmap Pygments pyparsing
python-dateutil PyYAML requests safetensors scipy sympy torch torchvision tqdm traitlets trimesh triton-windows truststore typing_extensions urllib3
xformers
""".split()

HUB = "models/hf/hub"
DA3 = "models--depth-anything--DA3NESTED-GIANT-LARGE-1.1"
MOGE = "models--microsoft--moge-2-vitl-normal"


class Copy:
    def __init__(self):
        self.files = {}  # 받는 곳 → 원본

    def put(self, src, to):
        first = self.files.setdefault(os.path.normcase(to), (src, to))[0]
        if first != src:
            raise SystemExit(f"이름이 겹칩니다: {to} ({first}, {src})")

    def tree(self, src, to, skip=lambda rel: False):
        if src.is_file():
            return self.put(src, to)
        if not src.is_dir():
            raise SystemExit(f"원래 프로젝트에 없습니다: {src}")
        for path in src.rglob("*"):
            rel = path.relative_to(src)
            if path.is_file() and "__pycache__" not in rel.parts and not skip(rel):
                self.put(path, f"{to}/{rel.as_posix()}")

    def run(self):
        def one(item):
            src, to = item
            dst, size = ROOT / to, src.stat().st_size
            if dst.exists() and dst.stat().st_size == size:
                return 0
            dst.parent.mkdir(parents=True, exist_ok=True)
            half = dst.with_name(dst.name + ".part")  # 도중에 끊겨도 반만 된 파일이 남지 않게
            shutil.copy2(src, half)
            os.replace(half, dst)
            return size

        with ThreadPoolExecutor(8) as pool:
            return sum(pool.map(one, self.files.values()))


def libraries(copy, main):
    installed, to = main / "app/vcpkg_installed/x64-windows", "libs/x64-windows"
    for name in HEADERS:
        copy.tree(installed / "include" / name, f"{to}/include/{name}")
    for name in LIBS:
        copy.put(installed / f"lib/{name}.lib", f"{to}/lib/{name}.lib")
    for name in DLLS:
        copy.put(installed / f"bin/{name}.dll", f"{to}/bin/{name}.dll")
    for name in NOTICES:
        copy.put(installed / f"share/{name}/copyright", f"{to}/share/{name}/copyright")
    for name, folders in NUGET.items():
        package = main / "app/packages" / name
        for path in package.iterdir():
            if path.name.upper().startswith(("LICENSE", "NOTICE", "THIRDPARTY")):
                copy.put(path, f"libs/packages/{name}/{path.name}")
        for folder in folders:
            copy.tree(package / folder, f"libs/packages/{name}/{folder}")


def python(copy, main):
    settings = dict(line.split(" = ", 1) for line in (main / ".venv_ai/pyvenv.cfg").read_text(encoding="utf-8").splitlines() if " = " in line)
    base, site = Path(settings["home"]), main / ".venv_ai/Lib/site-packages"
    copy.tree(base / "Lib", "python/Lib", lambda rel: rel.parts[0] in {"site-packages", "test", "idlelib", "turtledemo", "ensurepip", "lib2to3", "venv"})
    copy.tree(base / "DLLs", "python/DLLs", lambda rel: rel.name.startswith("_test") or rel.suffix == ".ico")
    copy.tree(base / "tcl", "python/tcl", lambda rel: rel.suffix in (".lib", ".sh"))
    for name in ("python.exe", "pythonw.exe", "python3.dll", "python311.dll", "vcruntime140.dll", "vcruntime140_1.dll", "LICENSE.txt"):
        copy.put(base / name, f"python/{name}")
    same = lambda name: name.lower().replace("_", "-").replace(".", "-")
    have = {same(d.metadata["Name"]): d for d in importlib.metadata.distributions(path=[str(site)])}
    for name in PACKAGES:
        for file in have[same(name)].files:
            path = Path(os.path.normpath(site / file))
            # 명령(Scripts), 컴파일할 때만 쓰는 것, 저장해 둔 바이트코드는 뺀다
            if site in path.parents and path.exists() and path.suffix not in (".lib", ".h", ".hpp", ".pyc", ".pth"):
                copy.put(path, f"python/Lib/site-packages/{path.relative_to(site).as_posix()}")


def snapshot(main, name):
    return next((main / HUB / name / "snapshots").iterdir())


def models(copy, main):
    for name in ("sam2/sam2.1_hiera_large.pt", "colmap_onnx/aliked-n16rot.onnx", "colmap_onnx/aliked-lightglue.onnx"):
        copy.put(main / "models" / name, f"models/{name}")
    copy.tree(snapshot(main, MOGE), snapshot(main, MOGE).relative_to(main).as_posix())
    da3 = snapshot(main, DA3)
    copy.tree(da3, da3.relative_to(main).as_posix(), lambda rel: rel.suffix == ".safetensors")  # 모델은 depth_model이 줄여 담는다
    copy.tree(main / "third_party/sam2-main/sam2", "third_party/sam2-main/sam2")
    for name in ("LICENSE", "LICENSE_cctorch"):
        copy.put(main / "third_party/sam2-main" / name, f"third_party/sam2-main/{name}")
    copy.put(main / "tools/spirula/spirula.exe", "tools/spirula/spirula.exe")


def settle(file):
    """safetensors는 이름표를 돌릴 때마다 다른 순서로 적는다. 바뀐 것이 없으면 파일도 같도록 이름순으로 다시 적는다 (길이는 그대로다)"""
    with open(file, "r+b") as f:
        size = struct.unpack("<Q", f.read(8))[0]
        head = json.loads(f.read(size))
        head["__metadata__"] = dict(sorted(head.get("__metadata__", {}).items()))
        text = json.dumps(head, ensure_ascii=False, separators=(",", ":")).encode()
        if len(text) > size:
            raise SystemExit(f"모델 파일의 머리글을 고쳐 적지 못했습니다: {file}")
        f.seek(8)
        f.write(text.ljust(size))


def depth_model(main):
    """AI 깊이 모델은 앱이 올릴 때와 같은 방법으로 줄여 담는다 (6.8 → 3.5GB). 계산 결과는 같다. 방금 복사한 Python으로 하므로 그 Python이 도는지도 함께 확인된다"""
    folder = snapshot(main, DA3)
    to = ROOT / folder.relative_to(main) / "model.safetensors"
    if to.exists():
        return
    half = to.with_suffix(".part")
    code = ("import sys, torch; sys.path.insert(0, sys.argv[1]); from da3_depth import shrink; from safetensors.torch import save_model; "  # 값을 나눠 쓰는 층이 있어 save_file은 안 된다
            "save_model(shrink(torch, sys.argv[2], False), sys.argv[3])")
    subprocess.run([str(ROOT / "python/python.exe"), "-I", "-B", "-X", "utf8", "-c", code, str(ROOT / "tools"), str(folder), str(half)], check=True)
    settle(half)
    os.replace(half, to)


def main():
    if len(sys.argv) != 2 or not (Path(sys.argv[1]) / "app/vcpkg_installed").is_dir():
        raise SystemExit(__doc__)
    source = Path(sys.argv[1]).resolve()
    if source == ROOT:
        raise SystemExit("원래 프로젝트의 폴더를 적어 주세요.")
    for what, step in {"C++ 라이브러리": libraries, "Python": python, "AI 모델과 Spirula": models}.items():
        t, copy = time.time(), Copy()
        step(copy, source)
        size = copy.run()
        print(f"{what}: 파일 {len(copy.files):,}개 가운데 {size / 2**30:.2f}GB 복사, {time.time() - t:.0f}초", flush=True)
    t = time.time()
    depth_model(source)
    print(f"AI 깊이 모델 줄여 담기 {time.time() - t:.0f}초")


if __name__ == "__main__":
    main()
