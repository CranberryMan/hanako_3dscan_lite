"""배포 도구(tools/release.py)를 작은 가짜 묶음으로 시험한다. 진짜 묶음이나 dist는 건드리지 않는다."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests")]
import make_package  # noqa: E402
import release  # noqa: E402
from app import family, wait_end  # noqa: E402

APP, NAME = make_package.APP, make_package.NAME


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


class Versions(unittest.TestCase):
    def test_suggest(self):
        self.assertEqual(release.suggest("0.9.0", None), "0.9.0")
        self.assertEqual(release.suggest("0.9.0", "0.9.0"), "0.9.1")
        self.assertEqual(release.suggest("0.9.2", "0.9.1"), "0.9.2")  # 이미 올려 두었다
        self.assertEqual(release.suggest("0.9.9", "0.10.0"), "0.10.1")  # 글자가 아니라 숫자로 견준다

    def test_write_version(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for name, *_ in release.VERSION_PLACES:
                write(root / name, (ROOT / name).read_bytes())
            old = {p: p.read_bytes() for p in root.rglob("*") if p.is_file()}
            self.assertEqual(release.write_version("1.12.3", root), old)
            self.assertEqual(release.current_version(root), "1.12.3")
            rc = (root / "app/Scan360App/Scan360App.rc").read_bytes()
            self.assertEqual((rc.count(b"1,12,3,0"), rc.count(b'"1.12.3"')), (4, 4))
            self.assertEqual(rc.count(b"\r\n"), old[root / "app/Scan360App/Scan360App.rc"].count(b"\r\n"))

            write(root / release.VERSION_H, b"nothing here")  # 찾을 곳이 없으면 아무 파일도 고치지 않는다
            with self.assertRaises(release.Stop):
                release.write_version("2.0.0", root)
            self.assertEqual((root / "app/Scan360App/Scan360App.rc").read_bytes(), rc)


class Updates(unittest.TestCase):
    def test_every_older_version_becomes_the_new_one(self):
        first = {"app/a.exe": [1, 1], "tools/spirula/spirula.exe": [9, 9], "python/x.py": [5, 5], "models/big.pt": [7, 7], "models/same.pt": [8, 8]}
        second = {**first, "models/big.pt": [7, 70], "python/new.py": [3, 3]}
        third = {**first, "app/a.exe": [2, 2], "python/new.py": [3, 3]}  # big.pt를 처음 것으로 되돌렸다
        picked = release.changed(third, [first, second])
        for old in (first, second):
            self.assertEqual({**old, **{n: third[n] for n in picked}}, third)
        self.assertNotIn("models/same.pt", picked)
        self.assertNotIn("tools/spirula/spirula.exe", picked)  # 도구 폴더에 있어도 큰 것은 바뀌었을 때만 넣는다


class Private(unittest.TestCase):
    def test_leaks(self):
        with tempfile.TemporaryDirectory() as temp:
            files = {"a.txt": b"clean", "b.json": b'{"p": "C:\\\\Users\\\\Someone\\\\x"}', "c.dll": "users\\someone".encode("utf-16-le"), "d.py": b"# Mail@Example.com"}
            for name, data in files.items():
                write(Path(temp) / name, data)
            home = Path("C:/Users/Someone")
            answer = subprocess.CompletedProcess([], 0, stdout="mail@example.com\n")
            with mock.patch.object(release.Path, "home", return_value=home), mock.patch.object(release.subprocess, "run", return_value=answer), \
                    mock.patch.object(release.shutil, "which", return_value="git"):
                words = release.private_words()
            found = release.leaks(sorted(Path(temp).iterdir()), words)
            self.assertEqual([(f.split(":")[0], Path(f).name) for f in found], [("사용자 폴더", "b.json"), ("사용자 폴더", "c.dll"), ("이메일", "d.py")])


class Package(unittest.TestCase):
    def test_no_bytecode(self):
        """저장해 둔 바이트코드에는 만든 PC의 폴더 이름이 적혀 있다"""
        with tempfile.TemporaryDirectory() as temp:
            for name in ("a.py", "__pycache__/a.cpython-311.pyc", "b/c.py", "b/__pycache__/c.cpython-311.pyc", "skipped.txt"):
                write(Path(temp) / "from" / name, b"x")
            package = make_package.Package(Path(temp) / "to")
            package.tree(Path(temp) / "from", "Lib", lambda rel: rel.suffix == ".txt")
            made = sorted(p.relative_to(temp).as_posix() for p in (Path(temp) / "to").rglob("*") if p.is_file())
            self.assertEqual(made, ["to/Lib/a.py", "to/Lib/b/c.py"])

    def test_list_of_files(self):
        """앱이 켤 때 빠진 것이 있는지 견주는 목록 (Trouble.cpp의 BrokenFiles): 크기, 탭, 빗금으로 이은 이름"""
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for name, size in ((f"app/{APP}", 7), ("python/Lib/a b.py", 0), ("설명 説明.html", 3)):
                write(root / name, b"x" * size)
            for _ in range(2):  # 다시 적어도 목록 자신은 들어가지 않는다
                made = make_package.write_list(root)
                lines = (root / make_package.LIST).read_bytes().decode("utf-8").split("\n")
                self.assertEqual(sorted(lines), ["", "0\tpython/Lib/a b.py", "3\t설명 説明.html", f"7\tapp/{APP}"])
                self.assertEqual(len(made), 3)
        mark = {make_package.LIST: [1, 1]}  # 작은 ZIP에 늘 들어간다. 옛 목록이 남으면 바뀐 파일을 깨진 것으로 본다
        self.assertEqual(release.changed(mark, [mark]), [make_package.LIST])


class Whole(unittest.TestCase):
    """점검과 빌드, 묶음을 가짜로 바꾸고 처음부터 끝까지"""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        write(self.root / "source.txt", "소스".encode())
        for name, *_ in release.VERSION_PLACES:
            write(self.root / name, (ROOT / name).read_bytes())
        self.old = {"app/ui/a.js": b"old", "python/lib.py": b"same", "models/m.pt": b"m" * 5000}
        zip = self.root / "old.zip"
        with zipfile.ZipFile(zip, "w") as z:
            for name, data in self.old.items():
                z.writestr(f"{NAME}/{name}", data)
        write(self.root / "docs/releases/0.9.0.json", json.dumps({"version": "0.9.0", "date": "", "sent": True, "files": release.listing(zip)}).encode())
        self.said = []

    def make(self, version="0.9.1", files=None, starts=0, send=True):
        files = files or {**self.old, "app/ui/a.js": b"new", "models/new.onnx": b"n" * 3000}
        r = release.Release(version, lambda *what: self.said.append(what), self.root, send)

        def package():
            for name, data in files.items():
                write(r.part / NAME / name, data)
            return "묶음"

        def package_after_cleaning():  # 진짜 package에서 도구를 부르는 곳만 바꾼다
            with mock.patch.object(r, "python", lambda *_, **__: (0, [package()])):
                return release.Release.package(r)

        r.inspect = lambda: setattr(r, "words", {b"secret": "비밀"}) or "문제 없음"
        r.build = lambda: "빌드"
        r.package = package_after_cleaning
        r.python = lambda *command, **_: (starts, ["켜짐"])
        return r

    def test_makes_everything(self):
        write(self.root / f"dist/0.8.5{release.UNFINISHED}/x.bin", b"left over")
        r = self.make()
        self.assertIn("0.9.0부터 쓰던 친구에게는", r.go())
        self.assertEqual([p.name for p in (self.root / "dist").iterdir()], ["0.9.1"])
        out = self.root / "dist/0.9.1"
        self.assertEqual(sorted(p.name for p in out.iterdir()), sorted([NAME, f"{NAME}.zip", f"{NAME}-update.zip", "보낼 글.txt"]))
        self.assertEqual(sorted(release.listing(out / f"{NAME}-update.zip")), ["app/ui/a.js", "models/new.onnx"])
        # 앞의 판에 작은 ZIP을 덮어쓴 것이 전체 ZIP과 같다
        for zip in ("old.zip", f"dist/0.9.1/{NAME}-update.zip"):
            zipfile.ZipFile(self.root / zip).extractall(self.root / "friend")
        zipfile.ZipFile(out / f"{NAME}.zip").extractall(self.root / "fresh")
        tree = lambda d: {p.relative_to(d).as_posix(): p.read_bytes() for p in d.rglob("*") if p.is_file()}
        self.assertEqual(tree(self.root / "friend"), tree(self.root / "fresh"))
        record = json.loads((self.root / "docs/releases/0.9.1.json").read_text("utf-8"))
        self.assertEqual(record["files"], release.listing(out / f"{NAME}.zip"))
        sources = zipfile.ZipFile(self.root / "docs/releases/0.9.1-source.zip").namelist()
        self.assertIn("source.txt", sources)
        self.assertIn("app/Scan360App/Scan360App.rc", sources)
        self.assertEqual([s for s in sources if s.startswith(("docs/", "dist/", "app/bin/"))], [])
        text = (out / "보낼 글.txt").read_text("utf-8-sig")
        self.assertIn("0.9.0부터 쓰던 분", text)
        self.assertIn("0.9.0 以降をお使いの方", text)

        # 그다음 판: 0.9.0에서 바로 올라올 사람을 위해 새 모델도 넣지만, 그 때문에 많이 커지면 바로 앞 판만 맡는다
        for version, extra, since, inside in (("0.9.2", 5000, "0.9.0", ["app/ui/a.js", "models/new.onnx"]), ("0.9.3", 1000, "0.9.1", ["app/ui/a.js"])):
            with mock.patch.object(release, "EXTRA", extra):
                self.assertIn(f"{since}부터 쓰던 친구에게는", self.make(version).go())
            self.assertEqual(sorted(release.listing(self.root / f"dist/{version}/{NAME}-update.zip")), inside)
            text = (self.root / f"dist/{version}/보낼 글.txt").read_text("utf-8-sig")
            self.assertIn(f"{since}부터 쓰던 분", text)
            self.assertEqual("0.9.1보다 앞의 판을 쓰던 분은" in text, since == "0.9.1")
            self.assertEqual("0.9.1 より前の版をお使いの方は" in text, since == "0.9.1")

    def test_only_for_my_computer(self):
        """내 PC용: ZIP도 기록도 남기지 않고, 쓰던 설정을 이어받는다"""
        mine = lambda version: self.make(version, files={**self.old, "app/x.txt": b"my Secret"}, send=False)  # 보내지 않으니 개인 정보도 보지 않는다
        with mock.patch.object(release, "RELEASE", self.root / "bin"):
            for folder, age in (("bin", 1), (f"dist/{NAME}/app", 3), (f"dist/0.8.0/{NAME}/app", 2)):
                write(self.root / folder / "recent.json", folder.encode())
                os.utime(self.root / folder / "recent.json", (1e9 + age, 1e9 + age))
            self.assertIn("켜면 됩니다", mine("0.9.1").go())
            out = self.root / "dist/0.9.1"
            self.assertEqual([p.name for p in out.iterdir()], [NAME])
            self.assertEqual((out / NAME / "app/recent.json").read_bytes(), f"dist/{NAME}/app".encode())
            self.assertFalse((out / NAME / "app/ui_lang.txt").exists())
            self.assertEqual([s[2] for s in self.said if s[0] == "step"], ["run", "ok", "run", "ok", "run", "ok", "skip", "run", "ok"])
            self.assertEqual(sorted(p.name for p in (self.root / "docs/releases").iterdir()), ["0.9.0.json", release.MINE])
            self.assertEqual((self.root / "docs/releases" / release.MINE).read_text("utf-8"), "0.9.1")

            write(out / NAME / "app/recent.json", b"used 0.9.1")
            mine("0.9.2").go()
            self.assertEqual((self.root / f"dist/0.9.2/{NAME}/app/recent.json").read_bytes(), b"used 0.9.1")
        # 그 뒤에 만드는 배포판은 친구가 가진 0.9.0을 바탕으로 한다
        with mock.patch.object(release, "EXTRA", 0):
            self.assertIn("0.9.0부터 쓰던 친구에게는", self.make("0.9.3").go())

    def test_next_version(self):
        root = self.root
        release.write_version("0.9.0", root)
        self.assertEqual(release.next_version(root), "0.9.1")
        write(root / "docs/releases" / release.MINE, b"0.9.1")
        self.assertEqual(release.next_version(root), "0.9.2")  # 내 PC용의 폴더는 이름을 바꾸거나 옮겼을 수 있다
        release.write_version("0.9.5", root)
        self.assertEqual(release.next_version(root), "0.9.5")

    def test_what_is_checked(self):
        """일본어와 개인 정보는 보낼 때만 막는다"""
        for send in (True, False):
            r = release.Release("0.9.1", lambda *_: None, self.root, send)
            for name in ("version", "computer", "contents", "tests"):
                setattr(r, f"see_{name}", lambda: "")
            for name in ("japanese", "private"):
                setattr(r, f"see_{name}", mock.Mock(side_effect=release.Stop(name)))
            if send:
                with self.assertRaisesRegex(release.Stop, "japanese\nprivate"):
                    r.inspect()
            else:
                r.inspect()

    def test_leaks(self):
        """새 파일이든 앞의 판에도 있던 파일이든 개인 정보가 있으면 나가지 않는다"""
        record = self.root / "docs/releases/0.9.0.json"
        for known in (False, True):
            r = self.make(files={"app/x.txt": b"my Secret"})
            if known:
                mark = release.listing(r.part / f"{NAME}.zip")["app/x.txt"]
                record.write_text(json.dumps({"version": "0.9.0", "date": "", "files": {"app/x.txt": mark}}), encoding="utf-8")
            with self.assertRaisesRegex(release.Stop, "밖에 나가면 안 되는 글"):
                r.go()
            self.assertFalse((self.root / "dist/0.9.1").exists())
            self.assertFalse((self.root / "docs/releases/0.9.1.json").exists())

    def test_does_not_start(self):
        with self.assertRaisesRegex(release.Stop, "켜지지 않습니다"):
            self.make(starts=1).go()
        self.assertFalse((self.root / "dist/0.9.1").exists())

    def test_cancel(self):
        r = self.make()
        package = r.package
        r.package = lambda: (package(), r.cancel())
        with self.assertRaises(release.Cancelled):
            r.go()
        self.assertEqual([s[1:3] for s in self.said if s[0] == "step"][-1], ("ZIP 만들기", "cut"))
        self.assertEqual(list((self.root / "dist").iterdir()), [])  # 만들던 것이 남지 않는다
        self.assertIn(("log", "만들다 만 폴더를 지웠습니다: dist\\0.9.1 (만드는 중)"), self.said)

    def test_cancel_waits_for_files_in_use(self):
        """막 끈 프로그램이 파일을 쥐고 있어도 놓을 때까지 다시 지워 본다"""
        r = self.make()
        package, held = r.package, []

        def stop():
            package()
            held.append(open(r.part / NAME / "models/m.pt", "rb"))
            threading.Timer(1.5, held[0].close).start()
            r.cancel()

        r.package = stop
        with self.assertRaises(release.Cancelled):
            r.go()
        self.assertTrue(held[0].closed)
        self.assertEqual(list((self.root / "dist").iterdir()), [])

    def test_cancel_stops_programs(self):
        """멈추면 부른 프로그램과, 그것이 부른 프로그램까지 꺼진다"""
        said = []
        r = release.Release("0.9.1", lambda _, line: (said.append(line), r.cancel()), self.root)
        child = "import subprocess, sys; p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)']); print(p.pid, flush=True); p.wait()"
        with self.assertRaises(release.Cancelled):
            r.run([release.PYTHON, "-c", child])
        self.assertIsNotNone(wait_end(int(said[0]), 5))
        self.assertEqual(family(int(said[0])), {})
        self.assertEqual(r.children, set())

    def test_version_rules(self):
        say = lambda *_: None
        for bad in ("1", "0.9", "0.9.1b", "0.8.9", "0.9.0"):
            with self.assertRaises(release.Stop, msg=bad):
                release.Release(bad, say, self.root).see_version()
        self.assertIn("작은 ZIP도", release.Release("0.9.1", say, self.root).see_version())
        self.assertIn("ZIP 없이", release.Release("0.9.1", say, self.root, send=False).see_version())
        self.make().go()
        with self.assertRaisesRegex(release.Stop, "이미 만들었습니다"):
            release.Release("0.9.1", say, self.root).see_version()
        shutil.rmtree(self.root / "dist/0.9.1")  # 보내지 않은 판은 지우고 다시 만들 수 있다
        again = release.Release("0.9.1", say, self.root)
        again.see_version()
        self.assertEqual(list(again.olds), ["0.9.0"])

    def test_failed_build_restores_the_version(self):
        r = release.Release("0.9.1", lambda *_: None, self.root)
        exe = self.root / "bin" / APP
        write(exe, b"the app I was using")
        os.utime(exe, (1e9, 1e9))
        before = (self.root / release.VERSION_H).read_bytes()

        def half(*_, **__):
            write(exe, b"half of it")
            return 1, ["a.cpp(1): error C2065: 'x'"]

        r.msbuild, r.run = "msbuild", half
        with mock.patch.object(release, "RELEASE", exe.parent), self.assertRaisesRegex(release.Stop, "error C2065"):
            r.build()
        self.assertEqual((self.root / release.VERSION_H).read_bytes(), before)
        # 쓰던 앱이 시각까지 그대로다. 시각이 새것이면 다음 빌드가 앱을 다시 만들지 않는다
        self.assertEqual((exe.read_bytes(), exe.stat().st_mtime), (b"the app I was using", 1e9))
        self.assertEqual([p.name for p in exe.parent.iterdir()], [APP])

        def whole(*_, **__):
            write(exe, "버전 0.9.1".encode("utf-16-le"))
            return 0, ["a.h(1): warning C4702: x", "a.h(1): warning C4702: x", "b.h(1): warning C4756: y"]

        said = []
        r.run, r.tell = whole, lambda *what: said.append(what[1])
        with mock.patch.object(release, "RELEASE", exe.parent):
            self.assertIn("0.9.1", r.build())
        self.assertIn("warning 2개는 실패가 아닙니다", said[0])  # 로그의 warning을 보고 걱정하지 않게
        self.assertEqual(release.current_version(self.root), "0.9.1")
        self.assertEqual([p.name for p in exe.parent.iterdir()], [APP])


if __name__ == "__main__":
    unittest.main()
