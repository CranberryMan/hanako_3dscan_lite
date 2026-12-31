"""화면에 나올 수 있는 한국어 글을 소스에서 모두 뽑아, 일본어 사전(ui/ja.js)에 빠진 것이 없는지 본다.

앱은 한국어로 적은 글을 화면에 나타나는 순간 일본어로 바꾼다(ui/lang.js). 그래서 소스에는 한국어만 있고, 바꿀 글은 사전 하나에 모여 있다.
값이 들어가는 자리는 {0}, {1}로 적는다: `사진 ${n}장` → "사진 {0}장", std::format("{}장 가운데 {}장") → "{0}장 가운데 {1}장"

사용 (이 폴더의 python으로):
  python -I -B tools/ja_strings.py            빠진 글과 이제 쓰지 않는 글의 수
  python -I -B tools/ja_strings.py --missing  빠진 글과 쓰지 않는 글을 모두 보여 준다
"""
from __future__ import annotations

import ast
import itertools
import json
import re
import sys
from html.parser import HTMLParser
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
UI = ROOT / "app/Scan360App/ui"
HANGUL = re.compile("[가-힣]")
SPACES = re.compile(r"\s+")
HOLE = "\0"  # 값이 들어가는 자리
FRAGMENT = re.compile(r"\s*<\w+[ >]")  # 코드가 만드는 HTML 조각
NOT_SHOWN = ("한국어",)  # 바꾸지 않는 글: 언어 이름


def clean(text: str) -> str:
    return SPACES.sub(" ", text).strip()


def emit(text: str, add, line: int):
    """값이 들어가는 자리에 번호를 붙여 넘긴다. 여러 줄이면 줄마다 따로 (화면에서도 줄마다 바꾼다)"""
    if "#version 300 es" in text:  # 그래픽카드에서 도는 코드
        return
    for part in [text] if FRAGMENT.match(text) else text.split("\n"):
        number = itertools.count()
        add(re.sub(HOLE, lambda _: "{%d}" % next(number), part), line)


# ---------- HTML ----------
class Page(HTMLParser):
    def __init__(self, add):
        super().__init__(convert_charrefs=True)
        self.add, self.skip = add, 0

    def handle_starttag(self, tag, attrs):
        if tag in ("script", "style"):
            self.skip += 1
        for name, value in attrs:
            if name in ("title", "placeholder", "aria-label", "alt") and value:
                self.add(value, self.getpos()[0])

    def handle_endtag(self, tag):
        if tag in ("script", "style"):
            self.skip -= 1

    def handle_data(self, data):
        if not self.skip:
            self.add(data, self.getpos()[0])


# ---------- JavaScript ----------
def js_strings(t: str, add, at=lambda i: 0):
    """따옴표 글과 템플릿 글을 찾는다. 템플릿의 ${…} 안에 든 글도 따로 찾는다."""
    i, n, last = 0, len(t), ""
    while i < n:
        c = t[i]
        if c.isspace():
            i += 1
            continue
        if t.startswith("//", i):
            i = t.find("\n", i) % (n + 1)
            continue
        if t.startswith("/*", i):
            i = t.find("*/", i) + 2
            continue
        if c == "/" and (last in "(,=:[!&|?{};\n" or last == ""):  # 정규식
            j, box = i + 1, False
            while t[j] != "/" or box:
                box = {"[": True, "]": False}.get(t[j], box)
                j += 2 if t[j] == "\\" else 1
            i, last = j + 1, "/"
            continue
        if c in "\"'`":  # "…" + "…"처럼 바로 이어 붙인 것은 하나로 본다
            start, text = i, ""
            while True:
                part, i = js_piece(t, i, add, at)
                text += part
                joined = re.compile(r"\s*\+\s*(?=[\"'`])").match(t, i)
                if not joined:
                    break
                i = joined.end()
            emit(text, add, at(start))
            last = c
            continue
        last = c
        i += 1


def js_piece(t: str, i: int, add, at) -> tuple[str, int]:
    """i에서 시작하는 따옴표 글 하나와 그 다음 자리"""
    q, out = t[i], []
    i += 1
    while t[i] != q:
        if t[i] == "\\":
            out.append(unescape(t[i:i + 2]))
            i += 2
        elif q == "`" and t.startswith("${", i):
            k, depth = i + 2, 1
            while depth:
                if t[k] == "`":
                    k = template_end(t, k)
                elif t[k] in "\"'":
                    end = t[k]
                    k += 1
                    while t[k] != end:
                        k += 2 if t[k] == "\\" else 1
                depth += {"{": 1, "}": -1}.get(t[k], 0)
                k += 1
            js_strings(t[i + 2:k - 1], add, lambda x, base=i + 2: at(base + x))
            out.append(HOLE)
            i = k
        else:
            out.append(t[i])
            i += 1
    return "".join(out), i + 1


def template_end(t: str, i: int) -> int:
    i += 1
    while t[i] != "`":
        if t[i] == "\\":
            i += 2
        elif t.startswith("${", i):
            depth, i = 1, i + 2
            while depth:
                if t[i] == "`":
                    i = template_end(t, i)
                depth += {"{": 1, "}": -1}.get(t[i], 0)
                i += 1
        else:
            i += 1
    return i


def unescape(s: str) -> str:
    return (s.replace("\\n", "\n").replace("\\t", "\t").replace('\\"', '"').replace("\\'", "'").replace("\\`", "`").replace("\\\\", "\\"))


# ---------- C++ ----------
def cpp_strings(t: str, add, at):
    """이어 적은 글("…" "…")은 하나로 본다."""
    i, n = 0, len(t)
    while i < n:
        if t.startswith("//", i):
            i = t.find("\n", i) % (n + 1)
        elif t.startswith("/*", i):
            i = t.find("*/", i) + 2
        elif t[i] == "'" and re.match(r"'(\\.|[^\\'])+'", t[i:i + 8]) and not (i and t[i - 1].isalnum()):
            i += len(re.match(r"'(\\.|[^\\'])+'", t[i:i + 8]).group())
        elif t[i] == "R" and t.startswith('R"(', i):
            i = t.find(')"', i) + 2
        elif t[i] == '"':
            start, out = i, []
            while True:
                j = i + 1
                while t[j] != '"':
                    j += 2 if t[j] == "\\" else 1
                out.append(unescape(t[i + 1:j]))
                m = re.compile(r'\s*(?://[^\n]*\n\s*)*(L?)"').match(t, j + 1)
                i = j + 1
                if not m:
                    break
                i = m.end() - 1
            emit(re.sub(r"\{(?::[^{}]*)?\}", HOLE, "".join(out)), add, at(start))
        else:
            i += 1


# ---------- Python (앱이 돌리는 AI 도구가 찍는 글) ----------
def python_strings(t: str, add):
    """f"…"와 보통 글. 함수의 설명과 명령줄 도움말(help=)은 화면에 나오지 않는다."""
    tree, hidden = ast.parse(t), set()
    for node in ast.walk(tree):
        if isinstance(node, (ast.Module, ast.FunctionDef, ast.ClassDef)) and isinstance(node.body[0], ast.Expr):
            hidden.add(id(node.body[0].value))
        elif isinstance(node, ast.JoinedStr):
            hidden.update(id(v) for v in node.values)
            emit("".join(v.value if isinstance(v, ast.Constant) else HOLE for v in node.values), add, node.lineno)
        elif isinstance(node, ast.Call):
            hidden.update(id(k.value) for k in node.keywords if k.arg in ("help", "description"))
    for node in ast.walk(tree):
        if isinstance(node, ast.Constant) and isinstance(node.value, str) and id(node) not in hidden:
            emit(node.value, add, node.lineno)


# ---------- 모으기 ----------
def collect() -> dict[str, str]:
    """글 → 처음 나온 곳"""
    found: dict[str, str] = {}

    def adder(name):
        def add(text, line):
            text = clean(text)
            if FRAGMENT.match(text) and name.endswith(".js"):
                Page(lambda part, _: add(part, line)).feed(text)
                return
            if HANGUL.search(text) and not text.startswith(NOT_SHOWN):
                found.setdefault(text, f"{name}:{line}")
        return add

    Page(adder("index.html")).feed((UI / "index.html").read_text("utf-8-sig"))
    for path in sorted(UI.glob("*.js")):
        if path.name in ("ja.js", "lang.js"):
            continue
        t = path.read_text("utf-8-sig")
        js_strings(t, adder(path.name), lambda i, t=t: t.count("\n", 0, i) + 1)
    for pattern in ("app/Scan360App/src/*.cpp", "app/Scan360Core/src/*", "app/Scan360Core/src/tex/*"):
        for path in sorted(ROOT.glob(pattern)):
            if path.suffix in (".cpp", ".h", ".inl") and path.name != "Trouble.cpp":  # Trouble: 남에게 보낼 기록 파일에만 적는 글
                t = path.read_text("utf-8-sig")
                cpp_strings(t, adder(path.name), lambda i, t=t: t.count("\n", 0, i) + 1)
    for name in ("da3_depth.py", "object_mask.py", "object_refine.py"):
        python_strings((ROOT / "tools" / name).read_text("utf-8-sig"), adder(name))
    return found


def dictionary() -> dict[str, str]:
    path = UI / "ja.js"
    if not path.exists():
        return {}
    t = path.read_text("utf-8-sig")
    return json.loads(t[t.index("{"):t.rindex("}") + 1])


def main():
    found, known = collect(), dictionary()
    missing = [k for k in found if k not in known]
    old = [k for k in known if k not in found]
    print(f"화면에 나올 수 있는 글 {len(found)}개, 빠진 것 {len(missing)}개, 이제 쓰지 않는 것 {len(old)}개")
    if "--missing" in sys.argv:
        for k in missing:
            print(f"빠짐\t{found[k]}\t{k}")
        for k in old:
            print(f"안 씀\t{k}")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
