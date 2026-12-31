"""lite만의 약속: 물체 모드만 있고, 화면과 앱과 도구와 사용법과 리드미가 서로 맞는다. 원래 프로그램에서 무언가를 옮겨 왔을 때 여기서 걸린다"""
import re
import sys
import unittest
from html import unescape
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import ja_strings  # noqa: E402
import make_package  # noqa: E402

APP = ROOT / "app"
UI = APP / "Scan360App/ui"
PROJECTS = ("Scan360App", "Scan360Core", "Scan360Launcher")
VIDEO = r"[Ii]nsta360|\.insv|[Ff]isheye|[Ee]quirect|360 ?영상|360°|360映像|어안|파노라마|[Pp]anorama|라이트 ?볼륨|[Ll]ight ?[Vv]olume"


def read(path):
    return path.read_text("utf-8-sig")


def code(*endings):
    return {p: read(p) for name in PROJECTS for p in (APP / name).rglob("*") if p.suffix in endings}


class OnlyObjects(unittest.TestCase):
    def test_nothing_about_video(self):
        """남은 것은 360 영상으로 만든 프로젝트를 열지 않는다는 말뿐이다"""
        files = {**{p: read(p) for p in UI.iterdir() if p.suffix in (".html", ".js", ".css")}, **code(".cpp", ".h", ".cu"), **{p: read(p) for p in (ROOT / "tools").glob("*.py")}}
        found = [(p.name, line.strip()[:160]) for p, text in files.items() for line in text.splitlines() if re.search(VIDEO, re.sub(r"(^|\s)(//|#).*", "", line))]
        refusal = r"360 영상으로 만든 프로젝트입니다|360映像から作ったプロジェクトです"
        self.assertEqual([f for f in found if not re.search(refusal, f[1])], [])
        self.assertTrue(any(name == "Project.cpp" for name, _ in found))

    def test_name(self):
        """원래 프로그램의 이름이 혼자 나오면 안 된다. 그 프로그램을 가리키는 말만 빼고"""
        for path in [*UI.iterdir(), *(APP / "Scan360App/src").iterdir()]:
            if path.suffix not in (".html", ".js", ".cpp", ".h", ".rc"):
                continue
            for line in read(path).splitlines():
                if re.search(r"하나코의 포토그라메트리(?! lite)|はなこのフォトグラメトリ(?! lite)", line):
                    with self.subTest(file=path.name, line=line.strip()[:120]):
                        self.assertRegex(line, r"360 영상|360映像|본 프로그램|本体")


class Fits(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.page = read(UI / "index.html")
        cls.scripts = {p.name: read(p) for p in UI.glob("*.js")}
        cls.bridge = read(APP / "Scan360App/src/Bridge.cpp")

    def test_elements(self):
        """스크립트가 찾는 것이 화면에 있다"""
        have = set(re.findall(r'\bid="([^"]+)"', self.page))
        for name, text in self.scripts.items():
            made = have | set(re.findall(r'\.id = "([^"]+)"', text))
            wanted = set(re.findall(r'(?:\$|getElementById)\("([^"$]+)"\)', text))
            self.assertEqual(sorted(wanted - made), [], name)

    def test_scripts_are_loaded(self):
        loaded = set(re.findall(r'<script[^>]* src="([^"]+)"', self.page))
        brought = {m for text in self.scripts.values() for m in re.findall(r'(?:from|import)\s*\(?"\./([^"]+)"', text)}
        self.assertEqual(loaded | brought, set(self.scripts))

    def test_requests(self):
        """화면이 부르는 요청을 앱이 받고, 앱이 받는 요청을 화면이 부른다"""
        asked = {r for name, text in self.scripts.items() if name != "ja.js" for r in re.findall(r'"((?:app|dialog|project|object|texture|job)\.[A-Za-z.]+)"', text)}
        taken = set(re.findall(r'type == "([^"]+)"', self.bridge))
        events = {r for r in asked if not r.startswith(("app.", "dialog.")) and re.search(rf'on\("{re.escape(r)}"', "".join(self.scripts.values()))}
        self.assertEqual(asked - taken - events - {"object.list"}, set())
        self.assertEqual({t for t in taken if "." in t} - asked, set())

    def test_tools(self):
        """앱이 부르는 AI 도구와 묶음에 넣는 도구가 같다"""
        called = {n for text in code(".cpp").values() for n in re.findall(r'"([a-z0-9_]+\.py)"', text)}
        tools = ROOT / "tools"
        used = {f"{m}.py" for n in called for m in re.findall(r"^\s*(?:from|import) (\w+)", read(tools / n), re.M) if (tools / f"{m}.py").exists()}
        self.assertEqual(called | used, set(make_package.TOOLS))

    def test_projects(self):
        """소스 폴더의 파일과 프로젝트 파일(.vcxproj)이 서로 맞는다"""
        for name in PROJECTS:
            listed = set()
            for path in re.findall(r'<(?:ClCompile|ClInclude|CudaCompile|CudaCompileFork|ResourceCompile|Image) Include="([^"]+)"', read(APP / name / f"{name}.vcxproj")):
                self.assertTrue((APP / name / path).resolve().is_file(), f"{name}: {path}")
                listed.add((APP / name / path).resolve())
            there = {p.resolve() for p in (APP / name).rglob("*") if p.suffix in (".cpp", ".cu")}
            self.assertEqual(sorted(str(p) for p in there - listed), [], name)


class Guide(unittest.TestCase):
    """사용법에 [이렇게] 적은 단추와 굵게 적은 화면 글이 정말 있는지"""

    def shown(self, name):
        text = re.sub(r"<br ?/?>", " ", read(UI / name))
        return {unescape(re.sub(r"<[^>]+>", "", b)) for b in re.findall(r"\[(?:<[^>]+>)*([^\[\]<\s][^\[\]<]*[^\[\]<\s])(?:<[^>]+>)*\]", text)}

    def test_buttons(self):
        texts = set(ja_strings.collect()) | {"사용법", "오픈소스"}
        self.assertEqual({b for b in self.shown("guide.html") if b not in texts}, set())
        self.assertEqual({b for b in self.shown("guide.ja.html") if b not in ja_strings.dictionary().values()}, set())

    def test_same_shape(self):
        shape = lambda name: re.findall(r"<(h1|h2|h3|li|tr|p|table|div)\b", read(UI / name))
        self.assertEqual(shape("guide.html"), shape("guide.ja.html"))


class Readme(unittest.TestCase):
    """세 언어의 리드미. 단추는 [**이렇게**] 적는다. 대괄호까지 굵게 하면 바로 뒤에 조사가 올 때 GitHub이 별표를 그대로 보여 준다"""

    @classmethod
    def setUpClass(cls):
        cls.ko, cls.en, cls.ja = (read(ROOT / name) for name in ("README.md", "README.en.md", "README.ja.md"))
        cls.words = ja_strings.dictionary()

    def buttons(self, text):
        return set(re.findall(r"\[\*\*(.+?)\*\*\]", text))

    def test_buttons(self):
        self.assertEqual(self.buttons(self.ko) - set(self.words), set())
        self.assertEqual(self.buttons(self.ja) - set(self.words.values()), set())
        table = {en: (ko, ja) for en, ko, ja in re.findall(r"^\| \*\*(.+?)\*\* \| (.+?) \| (.+?) \|$", self.en, re.M)}
        self.assertEqual(self.buttons(self.en) - set(table), set())
        self.assertEqual({ko: ja for ko, ja in table.values()}, {ko: self.words.get(ko) for ko, _ in table.values()})

    def test_messages(self):
        """맨 끝의 문제 표에 적은 안내 글은 화면에 나오는 글의 앞부분이다. 나머지 셋은 숫자가 들어가 줄여 적은 것, Windows의 글, 글자 크기"""
        for text, screen in ((self.ko, self.words), (self.ja, self.words.values())):
            rows = re.findall(r"^\| ([^|]+?) \|", text.split("\n## ")[-1], re.M)[1:]
            self.assertEqual(len([row for row in rows if not any(shown.startswith(row) for shown in screen)]), 3, rows)
        pairs = re.findall(r"^\| ([^|]+?)<br>([^|]+?) \|", self.en, re.M)
        self.assertEqual([ko for ko, ja in pairs if not any(k.startswith(ko) and j.startswith(ja) for k, j in self.words.items())], ["프로그램 파일이 없거나 망가졌습니다"])

    def test_same_shape(self):
        shape = lambda text: re.findall(r"^(#+|\d+\.|-|\||<img src=\S+?(?=\.|\"))(?!-)", text, re.M)
        self.assertEqual(shape(self.ko), shape(self.ja))
        self.assertEqual(shape(self.ko), shape(self.en[:self.en.index("\n## Button names")]))

    def test_links(self):
        for text in (self.ko, self.en, self.ja):
            for link in re.findall(r'(?:src="|\]\()([^")]+)', text):
                if not link.startswith(("https://", "#")):
                    self.assertTrue((ROOT / link).is_file(), link)


if __name__ == "__main__":
    unittest.main()
