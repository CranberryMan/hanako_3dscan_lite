"""나눠 줄 폴더를 만든다. 압축만 풀면 Python, CUDA, Visual C++을 설치하지 않은 PC에서도 돈다. 배포할 때는 release.py가 부른다.

사용: python\\python.exe -I -B -X utf8 tools\\make_package.py <만들 곳>
      python\\python.exe -I -B -X utf8 tools\\make_package.py --check    만들지 않고, 넣을 것이 모두 있는지만 본다

<만들 곳>\\hanako_photogra_lite\\ (이미 있으면 멈춘다)
  hanako_photogra_lite.exe    app\\HanakoLite.exe를 켠다
  app\\           앱과 DLL, 화면                 cuda\\       CUDA 13 DLL
  python\\        AI 도구를 돌리는 Python        tools\\      AI 도구, Spirula
  models\\        AI 모델                       third_party\\, licenses\\

- 이 프로젝트의 폴더가 묶음과 같은 모양이라 거의 그대로 옮긴다. 무엇이 들어 있는지는 get_materials.py에 적혀 있다.
- 먼저 앱을 Release로 빌드해 둔다. 소스가 실행 파일보다 새로우면 멈춘다.
- 20MB가 넘는 재료는 같은 드라이브면 하드 링크로 둔다. 자리를 더 쓰지 않는 대신, 만든 폴더의 그 파일을 고치면 원본도 바뀐다.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RELEASE = ROOT / "app/bin/Release"
NAME = "hanako_photogra_lite"  # 받은 사람이 보는 폴더와 실행 파일
APP, LAUNCHER = "HanakoLite.exe", NAME + ".exe"
VERSION = re.search(r'kAppVersion = "([\d.]+)"', (ROOT / "app/Scan360Core/include/scan360/Version.h").read_text(encoding="utf-8"))[1]
GUIDES = ("처음 읽어 주세요.txt", "はじめにお読みください.txt")
LIST = "app/files.txt"  # 묶음의 파일과 크기. 앱이 켤 때 빠진 것이 있는지 본다 (Trouble.cpp)
CUDA = Path(os.environ.get("CUDA_PATH_V13_4", r"C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v13.4")) / "bin/x64"
SYSTEM = Path(os.environ["SystemRoot"]) / "System32"
CRT = ("msvcp140", "vcruntime140", "concrt140", "vcomp140")
TOOLS = ("da3_depth.py", "object_mask.py", "object_refine.py", "colmap_cams.py")

README_KO = f"""하나코의 포토그라메트리 lite {VERSION}
Presented by はなこα

물체 하나를 빙 둘러 찍은 사진 20~40장으로 그 물체를 3D로 만듭니다.
VRChat 월드(Unity), Blender 같은 3D 프로그램, 3D 프린터에서 쓸 수 있습니다.

■ 필요한 PC
- Windows 10 또는 11
- NVIDIA RTX 20~50 시리즈 그래픽카드, 그래픽 메모리 8GB 이상
- 그래픽 드라이버 580 이상. 오래되었으면 https://www.nvidia.com/drivers/ 에서 새로 받습니다
- 메모리 32GB에서 시험했습니다
- 저장 공간: 이 폴더 약 12GB, 물체 하나에 약 0.5GB

■ 켜는 법
1. ZIP을 모두 풉니다. 자리가 넉넉한 드라이브의 짧은 경로가 좋습니다 (예: D:\\hanako).
   바탕 화면이나 문서 폴더는 OneDrive로 올라가는 PC가 많으니 피하세요.
2. 푼 폴더의 {NAME}를 두 번 누릅니다.
   "Windows의 PC 보호" 창이 뜨면 [추가 정보]를 누른 뒤 [실행]을 누릅니다. 서명하지 않은 프로그램이라 처음 한 번 뜹니다.
   "스마트 앱 컨트롤"이 막았다고 나오면 그 PC에서는 켤 수 없습니다. 알려지지 않은 프로그램을 막는 Windows 11의 기능입니다.
   Windows 보안 → 앱 및 브라우저 컨트롤 → 스마트 앱 컨트롤 설정에서 켜져 있는지 볼 수 있습니다.
   끄면 다른 프로그램도 살피지 않게 되고 Windows 버전에 따라 다시 켜기 어려울 수 있으니, 끌지는 직접 정하세요.
3. 오른쪽 위의 [사용법]부터 보세요. 그 옆 단추로 한국어와 일본어를 바꿉니다.

■ 알아 둘 것
- 작은 물체 전용입니다. 방이나 건물은 만들 수 없습니다.
- Unity 패키지를 만드는 데 Unity가 필요 없습니다. VRChat 월드 프로젝트에 가져다 놓기만 하면 됩니다.
- 새 판({NAME}-update.zip)을 받으면 프로그램을 끄고 ZIP을 두 번 눌러 엽니다. 안의 {NAME} 폴더를 지금 이 폴더가 놓인 곳(한 칸 위)으로 끌어다 놓고 덮어씁니다. 프로젝트와 설정은 그대로입니다.
- 지울 때는 이 폴더를 지우면 됩니다. 만든 결과는 프로젝트마다 정한 "결과를 저장할 폴더"에 따로 있습니다.
- 함께 들어 있는 AI 모델 가운데 둘(Depth Anything 3, MoGe-2)은 비상업 용도로만 쓸 수 있습니다. 자세한 내용은 프로그램 오른쪽 아래의 [오픈소스]와 licenses 폴더에 있습니다.
"""

README_JA = f"""はなこのフォトグラメトリ lite {VERSION}
Presented by はなこα

ひとつの物体のまわりをぐるりと撮った写真20〜40枚から、その物体を3Dにします。
VRChatのワールド（Unity）、Blenderなどの3Dソフト、3Dプリンターで使えます。

■ 必要なPC
- Windows 10 または 11
- NVIDIA RTX 20〜50シリーズのグラフィックボード、グラフィックメモリ8GB以上
- グラフィックドライバー 580以上。古い場合は https://www.nvidia.com/drivers/ から新しいものを入れてください
- メモリは32GBで動作を確認しています
- ディスクの空き: このフォルダーに約12GB、物体ひとつに約0.5GB

■ 起動のしかた
1. ZIPをすべて展開します。空きの多いドライブの、短いパスがおすすめです（例: D:\\hanako）。
   デスクトップやドキュメントは、OneDriveにアップロードされるPCが多いので避けてください。
2. 展開したフォルダーの {NAME} をダブルクリックします。
   「WindowsによってPCが保護されました」と出たら、[詳細情報] を押してから [実行] を押します。署名のないプログラムなので、最初に一度だけ出ます。
   「スマート アプリ コントロール」にブロックされたと出たら、そのPCでは起動できません。知られていないプログラムを止めるWindows 11の機能です。
   Windows セキュリティ → アプリとブラウザー コントロール → スマート アプリ コントロールの設定で、オンかどうかを確認できます。
   オフにするとほかのプログラムもチェックされなくなり、Windowsのバージョンによってはオンに戻しにくいことがあります。オフにするかどうかは、ご自身で決めてください。
3. まず右上の [使い方] をご覧ください。その隣のボタンで日本語と韓国語を切り替えます。

■ 知っておくこと
- 小さな物体専用です。部屋や建物は作れません。
- Unityパッケージを作るのにUnityは必要ありません。VRChatのワールドのプロジェクトに取り込んで置くだけです。
- 新しい版（{NAME}-update.zip）を受け取ったら、プログラムを終了し、ZIPをダブルクリックして開きます。中の {NAME} フォルダーを、今のこのフォルダーがある場所（1つ上）にドラッグして、ファイルを置き換えます。プロジェクトと設定はそのまま残ります。
- 削除するときは、このフォルダーを消すだけです。作った結果は、プロジェクトごとに決めた「結果を保存するフォルダー」に別にあります。
- 付属のAIモデルのうち2つ（Depth Anything 3、MoGe-2）は非商用でのみ使えます。くわしくは、プログラムの右下の [オープンソース] と licenses フォルダーをご覧ください。
"""


BSD = """BSD 3-Clause License

{}
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
"""


def imports(path):
    """실행 파일이 부르는 DLL 이름 (늦게 부르는 것 포함, 소문자)"""
    d = path.read_bytes()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    sections, size = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
    head = [struct.unpack_from("<IIII", d, pe + 24 + size + 40 * i + 8) for i in range(sections)]
    table = pe + 24 + (112 if struct.unpack_from("<H", d, pe + 24)[0] == 0x20B else 96)

    def at(rva):
        return next(rva - va + raw for vs, va, rs, raw in head if va <= rva < va + max(vs, rs))

    out = set()
    for index, step, field in ((1, 20, 12), (13, 32, 4)):
        rva = struct.unpack_from("<I", d, table + 8 * index)[0]
        p = at(rva) if rva else 0
        while p and (name := struct.unpack_from("<I", d, p + field)[0]):
            start = at(name)
            out.add(d[start : d.index(b"\0", start)].decode().lower())
            p += step
    return out


def needed(first, folder):
    """first와, 그것이 부르는 folder 안의 DLL 전부. 다른 곳에서 가져와야 하는 이름도 함께 준다"""
    have = {p.name.lower(): p for p in folder.iterdir()}
    files, others, todo = {}, set(), [n.lower() for n in first]
    while todo:
        name = todo.pop()
        if name in files:
            continue
        files[name] = have[name]
        for dll in imports(have[name]):
            (todo.append if dll in have else others.add)(dll)
    return list(files.values()), others


class Package:
    def __init__(self, root):
        self.root = root
        self.source = {}

    def claim(self, src, to):
        # 이름의 대소문자만 달라도 Windows에서는 같은 파일이라, 앞에 넣은 것을 말없이 덮어쓰게 된다
        first = self.source.setdefault(os.path.normcase(to), src)
        if first != src:
            raise SystemExit(f"묶음 안의 이름이 겹칩니다: {to} ({first}, {src})")

    def put(self, src, to):
        self.claim(src, to)
        dst = self.root / to
        dst.parent.mkdir(parents=True, exist_ok=True)
        # 빌드 결과는 다음 빌드가 같은 파일에 덮어쓸 수 있어 늘 복사한다
        if src.stat().st_size > 20 << 20 and RELEASE not in src.parents:
            try:
                os.link(src, dst)
                return
            except OSError:
                pass
        shutil.copy2(src, dst)

    def tree(self, src, to, skip=lambda rel: False):
        """폴더를 옮긴다. 저장해 둔 바이트코드에는 이 PC의 폴더 이름이 적혀 있어 늘 뺀다. 받은 PC에서 저절로 생긴다"""
        for path in src.rglob("*"):
            rel = path.relative_to(src)
            if path.is_file() and "__pycache__" not in rel.parts and not skip(rel):
                self.put(path, (Path(to) / rel).as_posix())

    def text(self, to, text, bom=False):
        dst = self.root / to
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(text, encoding="utf-8-sig" if bom else "utf-8", newline="\r\n")

    def holds(self, file):
        return self.root in file.parents


class Plan(Package):
    """만들지 않고, 넣을 것이 모두 있는지만 본다"""

    def __init__(self):
        super().__init__(ROOT)
        self.size, self.files = 0, None

    def put(self, src, to):
        self.claim(src, to)
        if not src.is_file():
            raise SystemExit(f"없는 파일: {src}")
        self.size += src.stat().st_size

    def text(self, to, text, bom=False):
        pass

    def holds(self, file):
        self.files = self.files or {os.path.normcase(p.resolve()) for p in self.source.values()}
        return os.path.normcase(file.resolve()) in self.files


def add_app(pkg):
    if not CUDA.is_dir():
        raise SystemExit(f"CUDA 13.4가 없습니다: {CUDA}. NVIDIA에서 받아 설치하세요.")
    files, others = needed([APP.lower()], RELEASE)
    for f in files:
        pkg.put(f, f"app/{f.name}")
    pkg.put(RELEASE / LAUNCHER, LAUNCHER)
    pkg.tree(ROOT / "app/Scan360App/ui", "app/ui")
    spirula = ROOT / "tools/spirula/spirula.exe"
    pkg.put(spirula, "tools/spirula/spirula.exe")

    cuda = [n for n in others if (CUDA / n).exists()]
    more, _ = needed([*cuda, "nvjitlink_130_0.dll"], CUDA)
    for f in more:
        pkg.put(f, f"cuda/{f.name}")

    redist = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Microsoft Visual Studio/2022"
    crt = {f.name.lower(): f for d in sorted(redist.glob("*/VC/Redist/MSVC/14.*/x64/Microsoft.VC143.*")) if d.name.endswith((".CRT", ".OpenMP"))
           for f in d.glob("*.dll")}
    missing = [n for n in others | imports(spirula)
               if not n.startswith((*CRT, "api-ms-", "ext-ms-")) and n not in cuda and n != "vulkan-1.dll" and not (SYSTEM / n).exists()]
    missing += [n for n in others if n.startswith(CRT) and n not in crt]
    if missing:
        raise SystemExit("찾지 못한 DLL: " + ", ".join(sorted(missing)))
    # Visual C++ 재배포 파일은 실행 파일이 있는 폴더마다 둔다 (설치되어 있지 않은 PC가 있다)
    for folder in ("app", "python", "tools/spirula"):
        for f in crt.values():
            if os.path.normcase(f"{folder}/{f.name}") not in pkg.source:
                pkg.put(f, f"{folder}/{f.name}")


def add_python(pkg):
    def only_here(rel):
        """배포 도구의 창(tkinter)은 이 PC에서만 쓴다. Visual C++ 파일은 앞에서 새것을 넣었다"""
        first, *rest = [part.lower() for part in rel.parts]
        return (first in ("tcl", "pythonw.exe") or first.startswith("vcruntime140") or first == "lib" and rest[0] == "tkinter"
                or first == "dlls" and rest[0].startswith(("tcl", "tk", "_tkinter")))

    pkg.tree(ROOT / "python", "python", only_here)


def add_tools(pkg):
    for name in TOOLS:
        pkg.put(ROOT / "tools" / name, f"tools/{name}")
    pkg.tree(ROOT / "third_party", "third_party")


def add_models(pkg):
    pkg.tree(ROOT / "models", "models")


def add_notices(pkg):
    pkg.put(ROOT / "THIRD_PARTY_LICENSES.md", "licenses/THIRD_PARTY_LICENSES.md")
    pkg.put(CUDA.parent.parent / "EULA.txt", "licenses/NVIDIA_CUDA_EULA.txt")
    pkg.text("licenses/ALIKED.txt", BSD.format("Copyright (c) 2022, Zhao Xiaoming"))
    pkg.text("licenses/LightGlue.txt", "Copyright 2023 ETH Zurich\n\n" + (ROOT / "third_party/sam2-main/LICENSE").read_text(encoding="utf-8"))
    seen = set()
    for path in sorted((ROOT / "libs/x64-windows/share").glob("*/copyright")):
        key = hashlib.sha256(path.read_bytes()).digest()
        if key not in seen:  # 같은 글이 여러 라이브러리에 들어 있기도 하다
            seen.add(key)
            pkg.put(path, f"licenses/{path.parent.name}.txt")
    for folder in sorted((ROOT / "libs/packages").iterdir()):
        for path in folder.iterdir():
            if path.name.upper().startswith(("LICENSE", "NOTICE", "THIRDPARTY")):
                pkg.put(path, f"licenses/{folder.name}/{path.name}")
    for name, text in zip(GUIDES, (README_KO, README_JA)):
        pkg.text(name, text, True)


def check(pkg):
    """AI 도구가 쓰는 것을 모두 불러 보고, 불러온 파일이 다 묶음에 있는지 본다. 이 PC에만 있는 것이 섞여 들면 받은 사람의 PC에서 멈춘다"""
    env = {k: v for k, v in os.environ.items() if k.upper() in ("SYSTEMROOT", "TEMP", "TMP", "USERNAME", "USERPROFILE", "APPDATA", "LOCALAPPDATA")}
    code = ("import sys, os, importlib, json; sys.path[:0] = [r'{0}\\tools', r'{0}\\third_party\\sam2-main']; "
            "[importlib.import_module(m) for m in ('da3_depth', 'object_mask', 'object_refine', 'depth_anything_3.api', 'sam2.build_sam')]; "
            "files = {{str(getattr(m, '__file__', '')) for m in list(sys.modules.values())}}; "
            "print('\\n' + json.dumps([f for f in files if os.path.isabs(f)]))").format(pkg.root)
    run = subprocess.run([pkg.root / "python/python.exe", "-I", "-B", "-X", "utf8", "-c", code], env={**env, "PATH": str(SYSTEM)}, cwd=pkg.root,
                         capture_output=True, encoding="utf-8", creationflags=subprocess.CREATE_NO_WINDOW)
    if run.returncode:
        raise SystemExit("AI 도구를 불러오지 못했습니다:\n" + run.stderr[-2000:])
    if outside := sorted(f for f in json.loads(run.stdout.splitlines()[-1]) if not pkg.holds(Path(f))):
        raise SystemExit(f"묶음에 없는 파일을 불러옵니다 ({len(outside)}개): " + ", ".join(outside[:5]))


def write_list(root):
    files = sorted(p for p in root.rglob("*") if p.is_file() and p != root / LIST)
    (root / LIST).write_text("".join(f"{p.stat().st_size}\t{p.relative_to(root).as_posix()}\n" for p in files), encoding="utf-8", newline="\n")
    return files


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    what = ap.add_mutually_exclusive_group(required=True)
    what.add_argument("dest", type=Path, nargs="?")
    what.add_argument("--check", action="store_true")
    a = ap.parse_args()
    if a.check:
        plan = Plan()
        for step in STEPS.values():
            step(plan)
        print(f"넣을 파일 {len(plan.source):,}개, 약 {plan.size / 2**30:.1f}GB. 모두 있습니다.")
        return
    root = a.dest.resolve() / NAME
    if root.exists():
        raise SystemExit(f"이미 있습니다: {root}. 지우거나 다른 곳을 고르세요.")
    for exe, sources in ((APP, ("Scan360App/src", "Scan360Core")), (LAUNCHER, ("Scan360Launcher",))):
        built = (RELEASE / exe).stat().st_mtime
        code = [p for d in sources for p in (ROOT / "app" / d).rglob("*") if p.suffix in (".cpp", ".h", ".cu", ".inl")]
        for p in (*code, *(ROOT / "app/Scan360App" / name for name in ("Scan360App.rc", "Scan360.ico"))):
            if p.stat().st_mtime > built:
                raise SystemExit(f"소스가 {exe}보다 새롭습니다. 먼저 Release로 빌드하세요: {p.relative_to(ROOT)}")

    pkg = Package(root)
    for what, step in STEPS.items():
        t = time.time()
        step(pkg)
        print(f"{what} {time.time() - t:.0f}초", flush=True)
    files = write_list(root)
    longest = max(len(str(p.relative_to(root))) for p in files)
    print(f"파일 {len(files):,}개, {sum(p.stat().st_size for p in files) / 2**30:.1f}GB, 가장 긴 경로 {longest}자")


STEPS = {"앱과 CUDA": add_app, "Python": add_python, "AI 도구": add_tools, "AI 모델": add_models, "안내와 라이선스": add_notices, "확인": check}

if __name__ == "__main__":
    main()
