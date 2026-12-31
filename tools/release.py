"""배포 도구: 점검하고, 버전을 올려 빌드하고, 친구에게 보낼 ZIP을 만들고, 켜지는지까지 본다. 배포.cmd를 두 번 누르면 창이 열린다.

  python\\python.exe -I -B -X utf8 tools\\release.py                          창
  python\\python.exe -I -B -X utf8 tools\\release.py --check                  점검만. 아무것도 만들거나 고치지 않는다
  python\\python.exe -I -B -X utf8 tools\\release.py --make 0.9.6             창 없이 배포판을 만든다
  python\\python.exe -I -B -X utf8 tools\\release.py --make 0.9.6 --no-zip    창 없이 내 PC용을 만든다. 폴더만 나오고 docs\\releases에 적지 않는다

dist\\<판 번호>\\
  hanako_photogra_lite.zip          처음 받는 사람
  hanako_photogra_lite-update.zip   앞의 판을 쓰는 사람. 덮어쓰면 새 판과 같아진다. 어느 판부터 되는지는 보낼 글에 적힌다
  보낼 글.txt                        누가 어느 파일을 받아 어떻게 하면 되는지 (한국어, 일본어)
  hanako_photogra_lite\\             이 PC에서 켜 볼 수 있는 폴더
docs\\releases\\
  내 PC용.txt                   마지막으로 만든 내 PC용의 번호. 다음 번호를 정할 때만 본다
  <판 번호>.json                묶음의 파일 목록 (크기, CRC-32). 다음 판의 작은 ZIP에 무엇을 넣을지 여기서 정한다
  <판 번호>-source.zip          그 판의 소스. GPL 부품이 들어 있어, 받은 사람이 달라고 하면 줄 수 있어야 한다
  <판 번호>-map.zip             그 판의 함수가 놓인 자리. 친구가 보낸 기록에서 갑자기 꺼진 자리를 읽을 때 쓴다

인터넷에 올리지는 않는다. 보내는 것은 사람이 한다.
"""
import argparse
import ctypes
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
import traceback
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from make_package import APP, GUIDES, LAUNCHER, NAME, RELEASE  # noqa: E402

PYTHON = Path(sys.executable).with_name("python.exe")  # 창은 pythonw로 돈다
STEPS = ("점검", "앱 빌드", "묶음 만들기", "ZIP 만들기", "확인")
SPACE, FOLDER = 30, 14  # GB. 배포판(폴더 12, 전체 ZIP 10, 작은 ZIP이 가장 클 때 4)과 내 PC용(폴더만)
EXTRA = 300 << 20  # 작은 ZIP이 더 앞의 판까지 맡느라 커져도 되는 만큼
UNFINISHED = " (만드는 중)"
NUMBER = r"\d+\.\d+\.\d+"
MINE = "내 PC용.txt"
SETTINGS = ("recent.json", "ui_lang.txt", "ui_zoom.txt")  # 앱이 제 옆에 적어 두는 것: 최근에 연 프로젝트, 언어, 화면 크기
SOURCES, MADE = ("app", "tools", "tests"), ("CLAUDE.md", "app/bin/", "app/obj/", "app/.vs/", "tools/spirula/")  # 소스가 든 폴더와, 소스가 아닌 것
VERSION_H = "app/Scan360Core/include/scan360/Version.h"
VERSION_PLACES = (  # 파일, 찾을 글, 바꿀 곳의 수
    (VERSION_H, r'(kAppVersion = ")[\d.]+(")', 1),
    ("app/Scan360App/Scan360App.rc", r'("(?:File|Product)Version", ")[\d.]+(")', 4),
    ("app/Scan360App/Scan360App.rc", r"((?:FILE|PRODUCT)VERSION )\d+,\d+,\d+(,0)", 4),
)
# 작은 ZIP에 늘 넣는 것: 앱을 고치면 바뀌는 작은 파일들
ALWAYS, HEAVY = (LAUNCHER, *GUIDES, "app/", "tools/", "licenses/"), ("tools/spirula/",)


class Stop(Exception):
    """사람이 고쳐야 이어 갈 수 있는 것. 글에 무엇을 하면 되는지 적는다"""


class Cancelled(Exception):
    pass


# ---------- 판 번호와 기록 ----------
def order(version):
    return tuple(map(int, version.split(".")))


def current_version(root=ROOT):
    return re.search(VERSION_PLACES[0][1].replace("[\\d.]+", "([\\d.]+)"), (root / VERSION_H).read_text(encoding="utf-8"))[2]


def suggest(now, last):
    """새 판 번호. 이미 올려 두었으면 그대로, 아니면 끝자리를 하나 올린다"""
    if last and order(now) <= order(last):
        a, b, c = order(last)
        return f"{a}.{b}.{c + 1}"
    return now


def next_version(root=ROOT):
    """내 PC용은 배포 기록에 없으니 따로 적어 둔 번호를 본다. dist의 폴더는 이름을 바꾸거나 옮길 수 있다"""
    home = root / "docs/releases"
    mine = (home / MINE).read_text("utf-8").split() if (home / MINE).exists() else []
    return suggest(current_version(root), max([*read_records(home), *mine], key=order, default=None))


def write_version(version, root=ROOT):
    """소스의 버전을 바꾸고, 되돌릴 수 있게 앞의 내용을 준다"""
    before, after = {}, {}
    for name, pattern, times in VERSION_PLACES:
        path = root / name
        before.setdefault(path, path.read_bytes())
        value = version.replace(".", ",") if "VERSION )" in pattern else version
        text, n = re.subn(pattern, rf"\g<1>{value}\g<2>", after.get(path) or before[path].decode("utf-8"))
        if n != times:
            raise Stop(f"버전을 적을 자리가 달라졌습니다: {name}. tools/release.py의 VERSION_PLACES를 맞춰 주세요.")
        after[path] = text
    for path, text in after.items():
        path.write_bytes(text.encode("utf-8"))
    return before


def read_records(folder):
    found = [json.loads(p.read_text(encoding="utf-8")) for p in folder.glob("*.json")]
    return {r["version"]: r for r in sorted(found, key=lambda r: order(r["version"]))}


def listing(file):
    """ZIP에 든 파일의 크기와 CRC-32. ZIP 끝의 목록만 읽는다"""
    with zipfile.ZipFile(file) as z:
        return {i.filename.split("/", 1)[1]: [i.file_size, i.CRC] for i in z.infolist() if not i.is_dir()}


def changed(files, olds):
    """앞의 판에 덮어쓸 파일. olds 가운데 어느 판을 쓰던 사람이든 새 판과 같아지게 고른다"""
    return [name for name, mark in files.items()
            if (name.startswith(ALWAYS) and not name.startswith(HEAVY)) or any(old.get(name) != mark for old in olds)]


def covered(files, records):
    """작은 ZIP이 맡을 앞의 판들. 바로 앞 판은 꼭 맡고, 더 앞의 것은 ZIP이 별로 커지지 않을 때만 맡는다. 그보다 앞을 쓰던 사람은 전체 ZIP을 받는다"""
    versions, k = [*records][::-1], 1
    weight = lambda n: sum(files[name][0] for name in changed(files, [records[v]["files"] for v in versions[:n]]))
    while k < len(versions) and weight(k + 1) <= weight(1) + EXTRA:
        k += 1
    return versions[:k][::-1]


# ---------- 개인 정보 ----------
def private_words(root=ROOT):
    """밖에 나가면 안 되는 글. 이 파일에 적어 두지 않고 그때그때 이 PC에서 읽는다"""
    home = os.path.splitdrive(Path.home())[1].strip("\\")
    words = {home: "사용자 폴더", home.replace("\\", "/"): "사용자 폴더", home.replace("\\", "\\\\"): "사용자 폴더"}
    if git := shutil.which("git"):
        mail = subprocess.run([git, "config", "user.email"], cwd=root, capture_output=True, encoding="utf-8", creationflags=subprocess.CREATE_NO_WINDOW).stdout.strip()
        words |= {mail: "이메일"} if mail else {}
    return {code: what for word, what in words.items() for code in (word.lower().encode("utf-8"), word.lower().encode("utf-16-le"))}


def leaks(paths, words):
    out = []
    for path in paths:
        data = path.read_bytes().lower()
        out += [f"{what}: {path}" for what in sorted({what for word, what in words.items() if word in data})]
    return out


# ---------- 보낼 글 ----------
def size(n):
    return f"{n / 2**30:.1f}GB" if n > 2**29 else f"{n / 2**20:.0f}MB"


def note(version, full, small, since, older):
    """since: 작은 ZIP을 쓸 수 있는 첫 판. older: 그보다 앞의 판도 나눠 준 적이 있는지"""
    ko, ja = [f"하나코의 포토그라메트리 lite {version}", ""], [f"はなこのフォトグラメトリ lite {version}", ""]
    ko += [f"■ 처음 받는 분: {NAME}.zip ({size(full)})", f'모두 풀고, 안의 "{GUIDES[0]}"부터 보세요.', ""]
    ja += [f"■ はじめての方: {NAME}.zip（{size(full)}）", f"すべて展開して、中の「{GUIDES[1]}」からご覧ください。", ""]
    if small:
        ko += [f"■ {since}부터 쓰던 분: {NAME}-update.zip ({size(small)})",
               f"프로그램을 끄고 ZIP을 두 번 눌러 엽니다. 안의 {NAME} 폴더를, 지금 쓰는 {NAME} 폴더가 놓인 곳으로 끌어다 놓고 덮어씁니다. 프로젝트와 설정은 그대로입니다."]
        ko += [f"{since}보다 앞의 판을 쓰던 분은 {NAME}.zip을 받아 같은 방법으로 덮어씁니다."] * older + [""]
        ja += [f"■ {since} 以降をお使いの方: {NAME}-update.zip（{size(small)}）",
               f"プログラムを終了し、ZIPをダブルクリックして開きます。中の {NAME} フォルダーを、今お使いの {NAME} フォルダーがある場所にドラッグして、ファイルを置き換えます。プロジェクトと設定はそのまま残ります。"]
        ja += [f"{since} より前の版をお使いの方は、{NAME}.zip を受け取って、同じ方法で置き換えてください。"] * older + [""]
    ko += ["■ 바뀐 점", "- ", ""]
    ja += ["■ 変わったところ", "- ", ""]
    return "\n".join([*ko, "─" * 30, "", *ja])


def persist(job, *what):
    """백신이 새 파일을 살피거나 막 끈 프로그램이 쥐고 있는 동안은 옮기거나 지우지 못한다. 10초까지 다시 해 본다"""
    for left in range(9, -1, -1):
        try:
            return job(*what)
        except OSError:
            if not left:
                raise
            time.sleep(1)


def msbuild():
    finder = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not finder.exists():
        return None
    run = subprocess.run([finder, "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-find", r"MSBuild\Current\Bin\MSBuild.exe"],
                         capture_output=True, encoding="utf-8", errors="replace", creationflags=subprocess.CREATE_NO_WINDOW)
    return next(iter(run.stdout.splitlines()), None)


class Release:
    """send: 친구에게 보낼 배포판인지. 아니면 내 PC용이라 ZIP 없이 폴더만 만든다
    tell(무엇, …)로 진행을 알린다: ("log", 글), ("warn", 글), ("step", 단계, "run"|"ok"|"bad"|"cut"|"skip", 글, 초), ("note", 단계, 글)"""

    def __init__(self, version, tell, root=ROOT, send=True):
        self.version, self.tell, self.root, self.send = version, tell, root, send
        self.out, self.part = root / "dist" / version, root / "dist" / (version + UNFINISHED)
        self.home = root / "docs/releases"
        self.records = read_records(self.home)
        self.olds = {v: r for v, r in self.records.items() if v != version}
        self.children, self.cut = set(), threading.Event()

    def cancel(self):
        self.cut.set()
        for child in list(self.children):  # 그것이 부른 프로그램까지
            subprocess.run(["taskkill", "/T", "/F", "/PID", str(child.pid)], capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)

    def alive(self):
        if self.cut.is_set():
            raise Cancelled

    def clean(self):
        """만들다 만 폴더를 지운다. 하나가 20GB쯤 된다"""
        for left in self.part.parent.glob("*" + UNFINISHED):
            persist(shutil.rmtree, left)
            self.tell("log", f"만들다 만 폴더를 지웠습니다: dist\\{left.name}")

    def run(self, command, show=True, **how):
        """프로그램 하나를 돌리며 나오는 글을 옮겨 적는다. 반환: (종료 코드, 글)"""
        self.alive()
        lines = []
        with subprocess.Popen(command, cwd=self.root, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              creationflags=subprocess.CREATE_NO_WINDOW, **how) as child:
            self.children.add(child)
            if self.cut.is_set():  # 막 부르는 사이에 멈췄다
                self.cancel()
            for raw in child.stdout:
                try:
                    line = raw.decode("utf-8").rstrip()
                except UnicodeDecodeError:  # Visual Studio의 도구는 Windows의 언어로 적는다
                    line = raw.decode("mbcs", "replace").rstrip()
                if line:
                    lines.append(line)
                    if show:
                        self.tell("log", line)
        self.children.discard(child)
        self.alive()
        return child.returncode, lines

    def python(self, *command, show=True):
        return self.run([PYTHON, "-X", "utf8", "-B", "-u", *command], show)

    # ---------- 1. 점검 ----------
    def inspect(self):
        """만들기 전에 알 수 있는 문제를 모두 모아 한꺼번에 알린다. 일본어와 개인 정보는 남에게 보낼 때만 본다"""
        sending = (self.see_japanese, self.see_private) if self.send else ()
        with ThreadPoolExecutor() as pool:
            jobs = [pool.submit(job) for job in (self.see_version, self.see_computer, self.see_contents, self.see_tests, *sending)]
        problems = []
        for job in jobs:
            try:
                self.tell("log", "✓ " + job.result())
            except Stop as e:
                problems.append(str(e))
                self.tell("warn", "✗ " + str(e))
        self.alive()
        if problems:  # 자세한 것은 기록에 있다
            raise Stop("\n".join(p.split("\n")[0] for p in problems))
        return "문제 없음"

    def see_version(self):
        if not re.fullmatch(NUMBER, self.version):
            raise Stop("판 번호는 0.9.1처럼 숫자 셋으로 적어 주세요.")
        last = next(reversed(self.records), None)
        if last and (order(self.version) < order(last) or self.records.get(self.version, {}).get("sent")):
            raise Stop(f"판 번호를 {last}보다 크게 적어 주세요. {last}까지는 이미 배포했습니다.")
        if self.out.exists():
            raise Stop(f"{self.version}은 이미 만들었습니다. 아직 아무에게도 보내지 않았으면 dist\\{self.version} 폴더를 지우고 다시 누르세요. 보냈으면 번호를 올리세요.")
        return f"새 판 {self.version} · " + ("ZIP 없이 이 PC에서 쓸 폴더만 만듭니다" if not self.send else "앞의 판을 쓰는 사람이 받을 작은 ZIP도 만듭니다" if self.olds else "앞 판의 기록이 없어 전체 ZIP만 만듭니다")

    def see_computer(self):
        now = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW).stdout.lower()
        if any(f'"{name}"'.lower().encode() in now for name in (APP, LAUNCHER)):
            raise Stop("하나코의 포토그라메트리 lite가 켜져 있습니다. 창을 닫고 다시 누르세요.")
        self.msbuild = msbuild()
        if not self.msbuild:
            raise Stop("앱을 빌드할 도구가 없습니다. Visual Studio Installer에서 'C++를 사용한 데스크톱 개발'을 설치하세요.")
        free, need = shutil.disk_usage(self.root).free / 2**30, SPACE if self.send else FOLDER
        if free < need:
            raise Stop(f"저장 공간이 모자랍니다. {need}GB가 필요한데 {free:.0f}GB 남았습니다. 다 보냈거나 쓰지 않는 판의 dist 폴더는 지워도 됩니다.")
        return f"빌드 도구와 저장 공간 ({free:.0f}GB 남음)"

    def see_contents(self):
        code, lines = self.python("-I", "tools/make_package.py", "--check", show=False)
        if code:
            raise Stop("묶음에 넣을 것이 모자랍니다. " + "\n".join(lines[-8:]))
        return lines[-1]

    def see_tests(self):
        code, lines = self.python("-m", "unittest", "discover", "-s", "tests", "-p", "test_*.py", show=False)
        if code:
            raise Stop("시험에서 걸렸습니다.\n" + "\n".join(lines[-25:]))
        return "시험 " + next(line.split()[1] for line in lines if line.startswith("Ran ")) + "개"

    def see_japanese(self):
        code, lines = self.python("-I", "tools/ja_strings.py", "--missing", show=False)
        if code:
            raise Stop("일본어로 옮기지 않은 글이 있습니다. app/Scan360App/ui/ja.js에 더하세요.\n" + "\n".join(lines[1:12]))
        return "일본어 · " + lines[0]

    def sources(self):
        """사람이 쓴 것만. 받아 온 재료(libs, python, models, third_party)와 만든 것은 뺀다"""
        found = [*self.root.iterdir(), *(p for d in SOURCES for p in (self.root / d).rglob("*"))]
        return sorted(p for p in found if p.is_file() and "__pycache__" not in p.parts and not p.relative_to(self.root).as_posix().startswith(MADE))

    def see_private(self):
        self.words = private_words(self.root)
        paths = self.sources()
        if found := leaks(paths, self.words):
            raise Stop("밖에 나가면 안 되는 글이 소스에 있습니다.\n" + "\n".join(found[:10]))
        return f"소스 {len(paths)}개에 개인 정보 없음"

    # ---------- 2. 앱 빌드 ----------
    def build(self):
        # 링크하다 멈추면 앱이 덜 써진 채로 남는다. 쓰던 앱을 옆에 두었다가 되돌린다
        aside = {exe: exe.with_suffix(".before") for exe in (RELEASE / APP, RELEASE / LAUNCHER) if exe.exists()}
        before = write_version(self.version, self.root)
        try:
            for exe, old in aside.items():
                persist(os.replace, exe, old)
            (RELEASE / APP).with_suffix(".pdb").unlink(missing_ok=True)  # 깨진 것이 남아 있으면 링크가 실패한다. 빌드가 다시 만든다
            code, lines = self.run([self.msbuild, self.root / "app/HanakoLite.sln", "-m", "-nr:false", "-p:Configuration=Release", "-p:Platform=x64", "-v:minimal", "-nologo"],
                                   env={**os.environ, "_MSPDBSRV_ENDPOINT_": f"release_{os.getpid()}"})
            errors = [line for line in lines if re.search(r"\berror [A-Z]+\d+", line)]
            if code or errors:
                raise Stop("앱을 빌드하지 못했습니다. 소스를 고쳐야 합니다.\n" + "\n".join(errors[:6] or lines[-6:]))
            if self.version.encode("utf-16-le") not in (RELEASE / APP).read_bytes():
                raise Stop("빌드한 앱에 새 버전이 적히지 않았습니다.")
            if warnings := {line.strip() for line in lines if re.search(r"\bwarning [A-Z]+\d+", line)}:
                self.tell("log", f"위의 warning {len(warnings)}개는 실패가 아닙니다. 앱은 제대로 만들어졌습니다. 소스를 고칠 때 볼 것입니다.")
        except BaseException:
            for path, data in before.items():
                path.write_bytes(data)
            for exe, old in aside.items():
                if old.exists():
                    persist(os.replace, old, exe)
            raise
        for old in aside.values():
            old.unlink()
        return f"버전 {self.version}"

    # ---------- 3. 묶음 ----------
    def package(self):
        self.clean()
        code, lines = self.python("-I", "tools/make_package.py", self.part)
        if code:
            raise Stop("묶음을 만들지 못했습니다.\n" + "\n".join(lines[-6:]))
        return lines[-1]

    # ---------- 4. ZIP ----------
    def zips(self):
        folder = self.part / NAME
        names = sorted(p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file())
        self.full, self.small = self.part / f"{NAME}.zip", None
        self.pack(self.full, folder, names)
        self.files, self.since = listing(self.full), None
        if self.olds:
            versions = covered(self.files, self.olds)
            self.small, self.since = self.part / f"{NAME}-update.zip", versions[0]
            self.pack(self.small, folder, changed(self.files, [self.olds[v]["files"] for v in versions]))
        return f"전체 {size(self.full.stat().st_size)}" + (f" · {self.since}부터 쓰던 사람이 받을 것 {size(self.small.stat().st_size)}" if self.small else "")

    def pack(self, dest, folder, names):
        total, done = sum((folder / n).stat().st_size for n in names), 0
        with zipfile.ZipFile(dest, "w") as z:
            for name in names:
                info = zipfile.ZipInfo.from_file(folder / name, f"{NAME}/{name}")
                # AI 모델은 더 줄지 않는다
                info.compress_type = zipfile.ZIP_STORED if name.endswith((".safetensors", ".pt", ".pth", ".onnx")) else zipfile.ZIP_DEFLATED
                with open(folder / name, "rb") as src, z.open(info, "w") as to:
                    while block := src.read(8 << 20):
                        self.alive()
                        to.write(block)
                        done += len(block)
                        self.tell("note", "ZIP 만들기", f"{dest.name} {done / total:.0%}")

    # ---------- 5. 확인 ----------
    def verify(self):
        folder = self.part / NAME
        if self.send:
            self.verify_zips(folder)
        self.tell("note", "확인", "묶음을 켜 보는 중")
        code, lines = self.python("tests/check_run.py", "--package", folder)
        if code:
            raise Stop("묶음이 제대로 켜지지 않습니다.\n" + "\n".join(lines[-8:]))
        if self.send:
            self.record()
        else:
            self.inherit()
            self.home.mkdir(parents=True, exist_ok=True)
            (self.home / MINE).write_text(self.version, "utf-8")
        try:
            persist(os.replace, self.part, self.out)
        except PermissionError:
            raise Stop(f"폴더의 이름을 바꾸지 못했습니다. '{self.part.name}' 폴더를 연 창을 닫고, 이름을 '{self.out.name}'으로 바꿔 주세요. 나머지는 다 되었습니다.")
        return "켜지고, ZIP도 온전함" if self.send else "켜짐"

    def verify_zips(self, folder):
        for zip in filter(None, (self.full, self.small)):
            self.tell("note", "확인", f"{zip.name}을 다시 읽는 중")
            self.reread(zip)
        self.tell("log", "✓ ZIP을 끝까지 다시 읽음")
        # 앞 판과 같은 파일도 본다. 앞 판이 틀렸을 수 있다. 아주 큰 것은 남이 만든 모델과 DLL이다
        seen = [folder / n for n, mark in self.files.items() if mark[0] < 200 << 20]
        self.tell("note", "확인", "개인 정보가 있는지 보는 중")
        if found := leaks(seen, self.words):
            raise Stop("밖에 나가면 안 되는 글이 묶음에 있습니다.\n" + "\n".join(found[:10]))
        self.tell("log", f"✓ 묶음의 {len(seen):,}개에 개인 정보 없음")

    def reread(self, file):
        """끝까지 읽으면 zipfile이 CRC-32를 견준다"""
        names = zipfile.ZipFile(file).namelist()

        def part(k):
            with zipfile.ZipFile(file) as z:
                for name in names[k::4]:
                    with z.open(name) as f:
                        while f.read(8 << 20):
                            self.alive()

        with ThreadPoolExecutor(4) as pool:
            list(pool.map(part, range(4)))

    def inherit(self):
        """내 PC용은 판마다 새 폴더라, 쓰던 앱의 설정을 가장 새것으로 이어받는다. 받은 사람은 쓰던 폴더에 덮어쓰니 그대로 남는다"""
        homes = [RELEASE, *(d / "app" for d in (self.root / "dist" / NAME, *(self.root / "dist").glob("*/" + NAME)))]
        for name in SETTINGS:
            if used := [h / name for h in homes if (h / name).exists()]:
                shutil.copy2(max(used, key=lambda p: p.stat().st_mtime), self.part / NAME / "app" / name)

    def record(self):
        """다음 판을 위한 기록과 보낼 글을 남긴다. 내 PC용은 적지 않는다. 적으면 친구에게 없는 판을 바탕으로 작은 ZIP을 만들게 된다"""
        self.home.mkdir(parents=True, exist_ok=True)
        paths = self.sources()  # ZIP을 열기 전에 정한다. 만드는 중인 ZIP이 저를 담으면 끝나지 않는다
        with zipfile.ZipFile(self.home / f"{self.version}-source.zip", "w", zipfile.ZIP_DEFLATED) as z:
            for path in paths:
                z.write(path, path.relative_to(self.root).as_posix())
        if (places := (RELEASE / APP).with_suffix(".map")).exists():
            with zipfile.ZipFile(self.home / f"{self.version}-map.zip", "w", zipfile.ZIP_DEFLATED) as z:
                z.write(places, places.name)
        record = {"version": self.version, "date": time.strftime("%Y-%m-%d"), "files": self.files}
        (self.home / f"{self.version}.json").write_text(json.dumps(record, ensure_ascii=False), encoding="utf-8")
        text = note(self.version, self.full.stat().st_size, self.small and self.small.stat().st_size, self.since, self.since != next(iter(self.olds), None))
        (self.part / "보낼 글.txt").write_text(text, encoding="utf-8-sig", newline="\r\n")

    # ---------- 차례대로 ----------
    def go(self, only_check=False):
        """반환: 다 된 뒤에 보여 줄 글"""
        began = time.time()
        for name, job in zip(STEPS, (self.inspect,) if only_check else (self.inspect, self.build, self.package, self.zips, self.verify)):
            if job == self.zips and not self.send:
                self.tell("step", name, "skip", "만들지 않음", 0)
                continue
            start = time.time()
            self.tell("step", name, "run", "", 0)
            try:
                result = job()
            except Cancelled:
                self.tell("note", name, "만들던 것을 지우는 중")
                try:
                    self.clean()
                except OSError as e:
                    self.tell("warn", f"만들던 폴더를 다 지우지 못했습니다. 다음에 만들 때 다시 지웁니다. ({e})")
                self.tell("step", name, "cut", "", time.time() - start)
                raise
            except BaseException:  # 만들던 폴더는 까닭을 볼 수 있게 둔다. 다음에 만들 때 지운다
                self.tell("step", name, "bad", "", time.time() - start)
                raise
            self.tell("step", name, "ok", result, time.time() - start)
        if only_check:
            return "점검을 마쳤습니다. 바로 만들 수 있습니다."
        took = f"다 만들었습니다 ({(time.time() - began) / 60:.0f}분)."
        if not self.send:
            return f"{took} [폴더 열기]를 누르고 {LAUNCHER}를 켜면 됩니다. 최근에 연 프로젝트와 언어는 쓰던 그대로입니다. 그 목록이 들어 있으니 이 폴더를 친구에게 보내지는 마세요. 보낼 것은 [배포판 만들기]로 따로 만듭니다."
        return (f"{took} 처음 받는 친구에게는 {NAME}.zip을"
                + (f", {self.since}부터 쓰던 친구에게는 {NAME}-update.zip을" if self.small else "") + " 보내면 됩니다. 함께 보낼 말은 '보낼 글.txt'에 있습니다.")


# ---------- 창 ----------
def window(make=Release):
    import tkinter as tk
    from tkinter import messagebox, ttk

    ctypes.windll.shcore.SetProcessDpiAwareness(1)
    root = tk.Tk()
    root.title("배포 · 하나코의 포토그라메트리 lite")
    root.iconbitmap(ROOT / "app/Scan360App/Scan360.ico")
    root.option_add("*Font", ("맑은 고딕", 10))
    ttk.Style().configure(".", font=("맑은 고딕", 10))
    unit = root.winfo_fpixels("1i") / 96
    px = lambda n: round(n * unit)
    root.geometry(f"{px(860)}x{px(640)}")
    root.minsize(px(680), px(480))
    page = ttk.Frame(root, padding=px(14))
    page.pack(fill="both", expand=True)

    head = ttk.Label(page)
    head.pack(anchor="w")

    def heading():
        records = read_records(ROOT / "docs/releases")
        last = next(reversed(records), None)
        head["text"] = f"지금 {current_version()}" + (f" · 마지막으로 만든 배포판 {last} ({records[last]['date']})" if last else "")

    row = ttk.Frame(page)
    row.pack(fill="x", pady=(px(10), px(6)))
    ttk.Label(row, text="새 판 번호").pack(side="left")
    version = tk.StringVar(value=next_version())
    entry = ttk.Entry(row, textvariable=version, width=9)
    entry.pack(side="left", padx=(px(8), px(16)))
    check, mine, whole, cancel = (ttk.Button(row, text=t) for t in ("점검만", "내 PC용 만들기", "배포판 만들기", "멈춤"))
    for b in (check, mine, whole, cancel):
        b.pack(side="left", padx=(0, px(6)))
    reveal = ttk.Button(row, text="폴더 열기")
    ttk.Label(page, foreground="#666666", text="내 PC용: ZIP 없이 이 PC에서 쓸 폴더만 만듭니다. 3분쯤\n배포판: 친구에게 보낼 ZIP 두 개와 보낼 글까지 만듭니다. 15분쯤").pack(anchor="w", pady=(0, px(10)))

    rows, marks = {}, {"run": ("▶", "#1f6feb"), "ok": ("✓", "#1a7f37"), "bad": ("✗", "#c62828"), "cut": ("■", "#8a6100"), "skip": ("–", "#888888"), "": ("○", "#888888")}
    table = ttk.Frame(page)
    table.pack(fill="x")
    table.columnconfigure(2, weight=1)
    for i, name in enumerate(STEPS):
        cells = [tk.Label(table, anchor="w") for _ in range(4)]
        for k, c in enumerate(cells):
            c.grid(row=i, column=k, sticky="w", padx=(0, px(10)), pady=px(2))
        cells[1]["text"] = name
        rows[name] = cells
    result = tk.Label(page, justify="left", anchor="w", wraplength=px(820), font=("맑은 고딕", 10, "bold"))
    result.pack(fill="x", pady=px(10))
    box = ttk.Frame(page)
    box.pack(fill="both", expand=True)
    log = tk.Text(box, wrap="word", state="disabled", relief="flat", background="#f5f5f5", font=("맑은 고딕", 9), padx=px(8), pady=px(6))
    bar = ttk.Scrollbar(box, command=log.yview)
    log["yscrollcommand"] = bar.set
    bar.pack(side="right", fill="y")
    log.pack(fill="both", expand=True)
    log.tag_configure("warn", foreground="#c62828")
    root.bind("<Configure>", lambda e: e.widget is root and result.configure(wraplength=e.width - px(40)))

    news, job = queue.Queue(), None

    def mark(name, state, text="", seconds=0):
        cells = rows[name]
        cells[0]["text"], cells[0]["fg"] = marks[state]
        cells[2]["text"], cells[3]["text"] = text, f"{seconds // 60:.0f}분 {seconds % 60:.0f}초" if seconds >= 60 else f"{seconds:.0f}초" if seconds else ""

    def busy(yes):
        for b in (check, mine, whole, entry):
            b["state"] = "disabled" if yes else "normal"
        cancel["state"] = "normal" if yes else "disabled"

    def start(only_check=False, send=True):
        nonlocal job
        for name in STEPS:
            mark(name, "")
        log.configure(state="normal")
        log.delete("1.0", "end")
        log.configure(state="disabled")
        reveal.pack_forget()
        result.configure(text="점검하는 중… 30초쯤 걸립니다." if only_check else f"만드는 중… 모두 {15 if send else 3}분쯤 걸립니다. 다른 일을 해도 됩니다. 끝에 프로그램이 잠깐 켜졌다가 저절로 꺼집니다.", fg="#444444")
        busy(True)
        job = make(version.get().strip(), lambda *what: news.put(what), send=send)

        def work():
            try:
                news.put(("end", "ok", job.go(only_check)))
            except Cancelled:
                news.put(("end", "cut", "멈췄습니다. 다시 누르면 처음부터 만듭니다."))
            except Stop as e:
                news.put(("end", "bad", str(e)))
            except BaseException:
                news.put(("log", traceback.format_exc()))
                news.put(("end", "bad", "예상하지 못한 문제가 생겼습니다. 아래에 적힌 글을 보고 고쳐야 합니다."))

        threading.Thread(target=work).start()  # 창을 닫아도 되돌리는 일까지 마치고 끝난다

    def listen():
        nonlocal job
        while not news.empty():
            what, *rest = news.get()
            if what == "step":
                mark(*rest)
            elif what == "note":
                rows[rest[0]][2]["text"] = rest[1]
            elif what == "end":
                result.configure(text=rest[1], fg={"ok": "#1a7f37", "bad": "#c62828"}.get(rest[0], "#8a6100"))
                if job.out.exists():
                    reveal.configure(command=lambda folder=job.out if job.send else job.out / NAME: os.startfile(folder))
                    reveal.pack(side="right")
                    if rest[0] == "ok":
                        version.set(next_version())
                job = None
                heading()
                busy(False)
            else:
                log.configure(state="normal")
                log.insert("end", rest[0] + "\n", what)
                log.configure(state="disabled")
                log.see("end")
        root.after(100, listen)

    def close():
        if job:
            if not messagebox.askyesno("배포", "만드는 중입니다. 멈추고 닫을까요?"):
                return
            job.cancel()
        root.destroy()

    check["command"], mine["command"], whole["command"] = lambda: start(only_check=True), lambda: start(send=False), start
    cancel["command"] = lambda: job and job.cancel()
    root.protocol("WM_DELETE_WINDOW", close)
    for name in STEPS:
        mark(name, "")
    heading()
    busy(False)
    listen()
    root.mainloop()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--make", metavar="판 번호")
    ap.add_argument("--no-zip", action="store_true", help="내 PC용. ZIP 없이 폴더만 만든다")
    a = ap.parse_args()
    if not a.check and not a.make:
        return window()

    def tell(what, *rest):
        if what == "step" and rest[1] == "run":
            print(f"\n[{rest[0]}]", flush=True)
        elif what == "step" and rest[1] != "skip":
            print(f"  {rest[2]} ({rest[3]:.0f}초)", flush=True)
        elif what in ("log", "warn"):
            print("  " + rest[0], flush=True)

    release = Release(a.make or next_version(), tell, send=not a.no_zip)
    try:
        print("\n" + release.go(only_check=not a.make))
    except Stop as e:
        sys.exit("\n멈췄습니다.\n" + str(e))
    except KeyboardInterrupt:
        release.cancel()
        sys.exit("\n멈췄습니다.")


if __name__ == "__main__":
    main()
