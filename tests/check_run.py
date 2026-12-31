"""앱을 켜서 사진 한 묶음으로 처음부터 끝까지: 새 프로젝트 → 만들기 → 다듬기 → 내보내기 → 일본어. 사진 20장이면 6분쯤 걸린다.

사용 (이 폴더에서):
  python\\python.exe -B tests\\check_run.py 사진폴더
  python\\python.exe -B tests\\check_run.py --done 만든프로젝트폴더          이미 만든 물체로 다듬기부터
  python\\python.exe -B tests\\check_run.py --package 묶음폴더 [사진폴더]    빌드한 앱 대신 나눠 줄 묶음을 켠다.
                                                                       사진이 없으면 켜지는지만 본다 (10초)

- 결과는 work/uitest/flow_1, flow_2 …에 남는다. 화면 갈무리(1_photos.png …)에는 사진의 배경이 나오니 남에게 보내기 전에 볼 것
- 묶음은 새로 깐 Windows에 있는 환경 변수만 넘겨 켠다. 이 PC의 CUDA나 Python이 보이면 묶음에 빠진 것이 있어도 모른다.
  임시 폴더는 사용자 이름이 일본어인 PC처럼 둔다. 묶음 안에 생긴 파일은 끝나면 지운다
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8")
sys.path.insert(0, str(Path(__file__).resolve().parent))
from app import ROOT, App, family, modules  # noqa: E402

FORMATS = ["unity", "obj", "glb", "fbx", "stl", "3mf"]
ENDINGS = {".unitypackage", ".obj", ".mtl", ".png", ".glb", ".fbx", ".stl", ".3mf"}
CLEAN = set("""allusersprofile appdata commonprogramfiles commonprogramfiles(x86) commonprogramw6432 computername comspec driverdata homedrive homepath
localappdata logonserver number_of_processors onedrive os pathext processor_architecture processor_identifier processor_level processor_revision programdata
programfiles programfiles(x86) programw6432 psmodulepath public sessionname systemdrive systemroot userdomain userdomain_roamingprofile username userprofile
windir""".split())
start = time.time()


def say(*what):
    print(f"[{time.time() - start:6.1f}]", *what, flush=True)


def check(name: str, ok):
    say("통과" if ok else "틀림", "|", name)
    if not ok:
        failed.append(name)


def mouse(app: App, kind: str, x: float, y: float, button="left", buttons=1, **more):
    app.page.command("Input.dispatchMouseEvent", type=kind, x=x, y=y, button=button, buttons=buttons, clickCount=1, **more)


def stroke(app: App, *points, button="left"):
    """3D 화면 위에서 끌기. 자리는 화면의 가로세로 비율(0~1)로"""
    box = app.js('(({ left, top, width, height }) => [left, top, width, height])(document.getElementById("objCanvas").getBoundingClientRect())')
    at = [(box[0] + box[2] * x, box[1] + box[3] * y) for x, y in points]
    held = {"left": 1, "right": 2, "middle": 4}[button]
    mouse(app, "mouseMoved", *at[0], button="none", buttons=0)
    mouse(app, "mousePressed", *at[0], button=button, buttons=held)
    for a, b in zip(at, at[1:]):
        for i in range(1, 9):
            mouse(app, "mouseMoved", a[0] + (b[0] - a[0]) * i / 8, a[1] + (b[1] - a[1]) * i / 8, button=button, buttons=held)
            time.sleep(0.03)
    time.sleep(0.1)
    mouse(app, "mouseReleased", *at[-1], button=button, buttons=0)
    time.sleep(0.4)


def make(app: App, photos: Path, out: Path) -> Path:
    files = sorted(str(p) for p in photos.iterdir() if p.suffix.lower() in (".jpg", ".jpeg", ".png", ".heic", ".webp"))
    say("사진", len(files), "장")
    app.answer("dialog.pickPhotos", files)
    app.answer("dialog.pickFolder", str(out))
    app.click("pickObjectFiles")
    time.sleep(1)
    check("사진을 고르면 저장할 폴더가 저절로 정해짐", app.js('document.getElementById("projectDir").value'))
    app.click("langSwitch")
    time.sleep(0.5)
    check(f"사진을 고른 첫 화면의 일본어 {app.korean_left()}", app.js('document.getElementById("objectFiles").value') and not app.korean_left())
    app.click("langSwitch")
    app.js('((e) => { e.value = "テスト: 物体?"; e.dispatchEvent(new Event("input")); })(document.getElementById("objectName"))')
    app.click("pickDir")
    time.sleep(1)
    check("빈 폴더를 고르면 거기에", Path(app.js('document.getElementById("projectDir").value')) == out)
    app.shot(out / "0_new.png")
    app.click("pickDir")
    time.sleep(1)
    folder = Path(app.js('document.getElementById("projectDir").value'))
    check("무언가 든 폴더를 고르면 그 아래에, 파일 이름에 못 쓰는 글자를 뺀 이름으로", folder.parent == out and folder.name and not set(':?') & set(folder.name))
    app.click("createProject")
    app.wait_for(f'document.querySelectorAll("#objGrid figure").length === {len(files)} && document.getElementById("objCancel").disabled', 90)
    say("사진을 넣음 |", app.text("objTime"))
    app.shot(out / "1_photos.png")
    app.click("objRun")
    last, end = "", time.time() + 1500
    while time.time() < end:
        time.sleep(1)
        message = app.text("objMsg") or ""
        if message.split(" · ")[0] != last:
            last = message.split(" · ")[0]
            say(message[:110])
        if app.js('document.getElementById("objCancel").disabled'):
            break
    check("3D가 만들어짐", app.js('!document.getElementById("objModel").hidden'))
    say((app.text("objStats") or "").replace("\n", " "))
    time.sleep(3)
    app.shot(out / "2_model.png")
    return folder


def trim(app: App, out: Path):
    app.click("objTrim")
    app.wait_for('!document.getElementById("trimBar").hidden && !document.getElementById("objViewMsg").offsetParent', 60)
    time.sleep(1.5)
    app.js('document.getElementById("trimReset").click()')  # 앞에서 같은 자리를 지워 둔 물체일 수 있다
    stroke(app, (0.5, 0.5), (0.62, 0.45), button="right")  # 돌려 보기
    before = app.text("trimMsg")
    stroke(app, (0.49, 0.5), (0.51, 0.52))  # 지우개
    check("지우개로 문지르면 [적용]을 누를 수 있음", app.js('!document.getElementById("trimApply").disabled'))
    app.shot(out / "3_trim.png")
    app.click("trimFillAll")
    time.sleep(1.5)
    say("다듬기 |", before, "|", app.text("trimMsg"))
    app.click("trimApply")
    app.wait_job(120)
    check("다듬은 모양에 텍스처를 다시 입힘", app.js('document.getElementById("trimApply").disabled'))
    app.click("trimClose")
    time.sleep(2)
    app.shot(out / "4_trimmed.png")


def export(app: App, folder: Path):
    app.js(f'document.querySelectorAll("#objExpFormats input").forEach((e) => {{ e.checked = {json.dumps(FORMATS)}.includes(e.value); e.dispatchEvent(new Event("change", {{ bubbles: true }})); }})')
    app.click("objExpRun")
    app.wait_job(120)
    say("내보내기 |", (app.text("objExpStats") or "").replace("\n", " "))
    made = {p.suffix.lower(): p.stat().st_size for p in (folder / "08_export").rglob("*") if p.is_file()}
    check(f"고른 형식이 모두 나옴: {', '.join(f'{k} {v / 1e6:.1f}MB' for k, v in sorted(made.items()))}", ENDINGS <= made.keys() and min(made.values()) > 0)
    with tarfile.open(max((folder / "08_export").rglob("*.unitypackage"), key=lambda p: p.stat().st_mtime)) as package:
        inside = [package.extractfile(e).read().decode("utf-8").strip() for e in package if e.name.endswith("/pathname")]
    check(f"Unity 패키지에 든 것: {', '.join(p.rsplit('/', 1)[1] for p in inside)}",
          sorted(p.rsplit(".", 1)[1] for p in inside) == ["asset", "mat", "png", "prefab"] and all(p.startswith("Assets/hanako_photogra/") for p in inside))


def japanese(app: App, out: Path):
    app.click("langSwitch")
    time.sleep(1.5)
    check(f"물체 화면의 일본어 {app.korean_left()}", not app.korean_left())
    app.shot(out / "5_japanese.png")
    app.js('document.querySelector(\'#objTabs button[data-view="photos"]\').click()')
    time.sleep(0.5)
    app.js('document.querySelectorAll("#objGrid img")[1].click()')
    time.sleep(1)
    check(f"사진 고치기 화면의 일본어 {app.korean_left()}", not app.korean_left())
    app.shot(out / "6_edit.png")
    app.js("document.querySelector('#steps button').click()")
    time.sleep(0.5)
    check(f"첫 화면의 일본어 {app.korean_left()}", not app.korean_left())
    app.click("langSwitch")
    time.sleep(0.5)


def ask(*command) -> str:
    return subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace", creationflags=subprocess.CREATE_NO_WINDOW).stdout


class Watch(threading.Thread):
    """도는 동안 가장 많이 쓴 그래픽 메모리와, 묶음 밖에서 가져다 쓴 것"""

    def __init__(self, app: App, inside: Path):
        super().__init__(daemon=True)
        self.app, self.inside, self.over = app, (str(inside).lower(), os.environ["SystemRoot"].lower()), threading.Event()
        self.before, self.most, self.outside, self.links = self.gpu(), 0, set(), set()

    def gpu(self) -> int:
        return int(ask("nvidia-smi", "--query-gpu=memory.used", "--format=csv,noheader,nounits").split()[0])

    def run(self):
        turn = 0
        while not self.over.wait(1):
            self.most, turn = max(self.most, self.gpu() - self.before), turn + 1
            if turn % 5:
                continue
            ours = [p for p, name in family(self.app.pid).items() if "webview" not in name.lower()]
            # WebView2는 Windows의 것이고, hook은 OBS 같은 다른 프로그램이 끼워 넣은 것이다
            self.outside |= {m for p in ours for m in modules(p) if not m.lower().startswith(self.inside) and not re.search("edgewebview|hook", m, re.I)}
            for line in ask("netstat", "-ano").splitlines():
                part = line.split()
                if len(part) == 5 and part[4].isdigit() and int(part[4]) in ours and not part[2].startswith(("127.", "0.0.0.0", "[::")):
                    self.links.add(part[2])


ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("photos", type=Path, nargs="?")
ap.add_argument("--done", type=Path, metavar="프로젝트")
ap.add_argument("--package", type=Path, metavar="묶음")
a = ap.parse_args()
if not (a.photos or a.done or a.package):
    ap.error("사진 폴더, --done, --package 가운데 하나는 적어 주세요.")

failed: list[str] = []
only_start = not (a.photos or a.done)
scratch = tempfile.TemporaryDirectory(prefix="hanako_", ignore_cleanup_errors=True) if only_start else None
out = Path(scratch.name) if scratch else next(d for d in (ROOT / f"work/uitest/flow_{i}" for i in range(1, 1000)) if not d.exists())
out.mkdir(parents=True, exist_ok=True)
how = {}
if a.package:
    package = a.package.resolve()
    temp = (Path(scratch.name) if scratch else out.with_name(out.name + "_temp")) / "花子"
    temp.mkdir(parents=True)
    env = {k: v for k, v in os.environ.items() if k.lower() in CLEAN}
    how = {"launcher": package / "hanako_photogra_lite.exe", "env": {**env, "PATH": r"C:\Windows\System32;C:\Windows", "TEMP": str(temp), "TMP": str(temp)}}
    settings = {f: f.read_bytes() for n in ("recent.json", "ui_lang.txt", "ui_zoom.txt") if (f := package / "app" / n).exists()}
    had = set(package.rglob("*"))
try:
    with App(**how) as app:
        say("켜짐 |", app.text("version"))
        watch = Watch(app, package) if a.package and not only_start else None
        if watch:
            watch.start()
        if only_start:
            time.sleep(3)
        else:
            if a.done:
                folder = a.done.resolve()
                app.open(folder)
                app.wait_for('!document.getElementById("objModel").hidden', 30)
                time.sleep(3)
            else:
                folder = make(app, a.photos.resolve(), out)
            trim(app, out)
            export(app, folder)
            japanese(app, out)
        check(f"화면의 오류 {app.errors()}", not app.errors())
        check(f"기록의 오류 {app.log('ERROR')}", not app.log("ERROR"))
        for line in app.log("WARN"):
            say("경고 |", line)
        if watch:
            watch.over.set()
            watch.join()
            say(f"가장 많이 쓴 그래픽 메모리 {watch.most:,}MB")
            check(f"묶음 밖의 파일 {sorted(watch.outside)}", not watch.outside)
            check(f"인터넷 연결 {sorted(watch.links)}", not watch.links)
    check("끄면 바로 꺼짐", app.code == 0)
finally:
    if a.package:
        for made in sorted(set(package.rglob("*")) - had, reverse=True):
            made.rmdir() if made.is_dir() else made.unlink()
        for file, data in settings.items():
            file.write_bytes(data)
if failed:
    print("틀린 것:", *failed, sep="\n  ")
else:
    say("모두 통과." if only_start else f"모두 통과. 결과: {out}")
sys.exit(bool(failed))
