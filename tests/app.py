"""앱을 따로 띄워 화면을 조작하는 시험 도우미. 표준 라이브러리만 쓴다.

실행 파일을 work/uitest/app에 복사해 켜므로 app/bin/Release의 설정과 최근 목록은 그대로다. 창은 화면 밖에 둔다.
나눠 줄 묶음은 받은 사람처럼 켜는 프로그램으로 켠다 (launcher).

    with App() as app:
        app.open("G:/…/물체 프로젝트")
        app.click("objRun")
        app.wait("job", 600)
        app.shot("work/uitest/끝.png")
"""
from __future__ import annotations

import base64
import ctypes
import ctypes.wintypes as win
import json
import os
import shutil
import socket
import struct
import subprocess
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILT = ROOT / "app/bin/Release"
ASIDE = ROOT / "work/uitest/app"


kernel = ctypes.WinDLL("kernel32", use_last_error=True)
kernel.OpenProcess.restype = kernel.CreateToolhelp32Snapshot.restype = win.HANDLE
for call in (kernel.CloseHandle, kernel.WaitForSingleObject, kernel.TerminateProcess, kernel.GetExitCodeProcess, kernel.Process32NextW, kernel.Module32NextW):
    call.argtypes = [win.HANDLE] + {"CloseHandle": [], "WaitForSingleObject": [win.DWORD], "TerminateProcess": [win.UINT]}.get(call.__name__, [ctypes.c_void_p])


class ProcessEntry(ctypes.Structure):
    _fields_ = [("size", win.DWORD), ("usage", win.DWORD), ("pid", win.DWORD), ("heap", ctypes.c_size_t), ("module", win.DWORD), ("threads", win.DWORD),
                ("parent", win.DWORD), ("priority", win.LONG), ("flags", win.DWORD), ("name", win.WCHAR * 260)]


class ModuleEntry(ctypes.Structure):
    _fields_ = [("size", win.DWORD), ("module", win.DWORD), ("pid", win.DWORD), ("usage", win.DWORD), ("own", win.DWORD), ("base", ctypes.c_void_p),
                ("bytes", win.DWORD), ("handle", win.HMODULE), ("name", win.WCHAR * 256), ("path", win.WCHAR * 260)]


def listing(kind: int, pid: int, entry, step) -> list:
    snapshot, out = kernel.CreateToolhelp32Snapshot(kind, pid), []
    if snapshot in (None, win.HANDLE(-1).value):  # 막 꺼졌거나 볼 수 없는 프로그램
        return out
    while True:  # Next는 처음 부르면 첫째 것부터 준다
        e = entry(size=ctypes.sizeof(entry))
        if not step(snapshot, ctypes.byref(e)):
            break
        out.append(e)
    kernel.CloseHandle(snapshot)
    return out


def family(pid: int) -> dict[int, str]:
    """그 프로그램과, 그것이 켠 프로그램들. 번호 → 이름"""
    every = [(e.pid, e.parent, e.name) for e in listing(2, 0, ProcessEntry, kernel.Process32NextW)]
    found = {p: name for p, _, name in every if p == pid}
    while more := {p: name for p, parent, name in every if parent in found and p not in found}:
        found |= more
    return found


def modules(pid: int) -> list[str]:
    """그 프로그램이 불러온 파일들의 경로. 맨 앞은 프로그램 자신"""
    return [e.path for e in listing(0x18, pid, ModuleEntry, kernel.Module32NextW)]


def wait_end(pid: int, seconds: float, kill=False) -> int | None:
    """꺼질 때까지 기다린다. 반환: 종료 코드, 아직 켜져 있으면 None"""
    handle = kernel.OpenProcess(0x100001 | 0x1000, False, pid)  # 기다리기, 끄기, 종료 코드 보기
    if not handle:
        return 0
    try:
        if kernel.WaitForSingleObject(handle, int(seconds * 1000)):
            if kill:
                kernel.TerminateProcess(handle, 1)
            return None
        code = win.DWORD()
        kernel.GetExitCodeProcess(handle, ctypes.byref(code))
        return code.value
    finally:
        kernel.CloseHandle(handle)


class Page:
    """WebView2의 개발자 도구 통로 (--remote-debugging-port)"""

    def __init__(self, port: int, alive):
        end = time.time() + 40
        while True:
            try:
                pages = [p for p in json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json", timeout=2)) if p["type"] == "page"]
                if pages:
                    break
            except (OSError, ValueError):
                pass
            if time.time() > end or not alive():
                raise RuntimeError("앱의 화면이 뜨지 않음")
            time.sleep(0.2)
        path = pages[0]["webSocketDebuggerUrl"].split(str(port), 1)[1]
        self.link = socket.create_connection(("127.0.0.1", port))
        self.link.settimeout(120)
        self.link.sendall((f"GET {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                           f"Sec-WebSocket-Key: {base64.b64encode(os.urandom(16)).decode()}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            head += self.link.recv(1)
        self.count = 0

    def read(self, n: int) -> bytes:
        out = b""
        while len(out) < n:
            part = self.link.recv(n - len(out))
            if not part:
                raise EOFError("앱의 화면이 꺼짐")
            out += part
        return out

    def receive(self) -> dict:
        out = b""
        while True:
            a, b = self.read(2)
            n = b & 127
            if n == 126:
                n = struct.unpack(">H", self.read(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", self.read(8))[0]
            data = self.read(n)
            if a & 15 in (0, 1, 2):
                out += data
                if a & 128:
                    return json.loads(out)

    def command(self, method: str, **params) -> dict:
        self.count += 1
        data, key = json.dumps({"id": self.count, "method": method, "params": params}).encode(), os.urandom(4)
        n = len(data)
        size = bytes([128 | n]) if n < 126 else b"\xfe" + struct.pack(">H", n) if n < 65536 else b"\xff" + struct.pack(">Q", n)
        self.link.sendall(b"\x81" + size + key + bytes(c ^ key[i & 3] for i, c in enumerate(data)))
        while True:
            reply = self.receive()
            if reply.get("id") == self.count:
                if "error" in reply:
                    raise RuntimeError(reply["error"])
                return reply["result"]


class App:
    """port: 둘을 함께 띄우려면 다르게. launcher: 나눠 줄 묶음의 켜는 프로그램. env: 이 PC의 것 대신 넘길 환경 변수"""

    def __init__(self, args=(), size=(1600, 900), port=9341, launcher: Path | None = None, env: dict | None = None):
        self.args, self.size, self.port, self.launcher, self.env = args, size, port, launcher, env

    def prepare(self) -> Path:
        ASIDE.mkdir(parents=True, exist_ok=True)
        for f in BUILT.glob("*.dll"):
            to = ASIDE / f.name
            if to.exists() and not to.samefile(f):
                to.unlink()
            if not to.exists():
                os.link(f, to)
        shutil.copy2(BUILT / "HanakoLite.exe", ASIDE)
        shutil.copytree(BUILT / "ui", ASIDE / "ui", dirs_exist_ok=True)
        (ASIDE / "ui_lang.txt").write_text("ko")
        return ASIDE / "HanakoLite.exe"

    def __enter__(self):
        exe = self.launcher or self.prepare()
        switches = (f"--remote-debugging-port={self.port} --remote-allow-origins=* --disable-features=CalculateNativeWinOcclusion "
                    "--disable-backgrounding-occluded-windows --disable-renderer-backgrounding")
        started = subprocess.Popen([str(exe), *map(str, self.args)], cwd="C:/", env={**(self.env or os.environ), "WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS": switches})
        self.pid = started.pid
        end = time.time() + 10
        while self.launcher and self.pid == started.pid:  # 켜는 프로그램은 앱을 켜고 바로 끝난다
            self.pid = next((p for p, name in family(started.pid).items() if name == "HanakoLite.exe"), self.pid)
            if not self.pid or time.time() > end:
                raise RuntimeError("켜는 프로그램이 앱을 켜지 못함")
        try:
            end = time.time() + 5
            while not self.windows() and time.time() < end:
                time.sleep(0.01)
            self.move()
            self.page = Page(self.port, lambda: self.pid in family(self.pid))
            self.wait_for('document.readyState === "complete" && !!window.Scan360 && Scan360.available', 30)
            self.move()
            # 화면의 오류를 모으고, 부른 요청을 적고, 창을 고르는 요청에는 answer에 적어 둔 것을 돌려준다
            self.js("""window._errors = []; window._calls = []; window._answer = {};
                addEventListener("error", (e) => _errors.push(`${e.message} ${e.filename}:${e.lineno}`));
                addEventListener("unhandledrejection", (e) => _errors.push(String(e.reason?.stack || e.reason)));
                (() => { const call = Scan360.call; Scan360.call = (type, ...rest) => { _calls.push(type); return type in _answer ? Promise.resolve(_answer[type]) : call(type, ...rest); }; })()""")
        except BaseException:
            self.close()
            raise
        return self

    def __exit__(self, *_):
        self.close()

    # ---------- 창 ----------
    def windows(self) -> list[int]:
        found, user32 = [], ctypes.windll.user32

        @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
        def each(handle, _):
            owner = ctypes.c_ulong()
            user32.GetWindowThreadProcessId(ctypes.c_void_p(handle), ctypes.byref(owner))
            if owner.value == self.pid and user32.IsWindowVisible(ctypes.c_void_p(handle)):
                found.append(handle)
            return True

        user32.EnumWindows(each, 0)
        return found

    def move(self, x=-9000, y=100):
        for handle in self.windows():
            ctypes.windll.user32.SetWindowPos(ctypes.c_void_p(handle), 0, x, y, *self.size, 0x4 | 0x10)

    def resize(self, width: int, height: int):
        self.size = (width, height)
        self.move()
        time.sleep(0.5)

    def close(self):
        for handle in self.windows():
            ctypes.windll.user32.PostMessageW(ctypes.c_void_p(handle), 0x10, 0, 0)
        self.code = wait_end(self.pid, 25, kill=True)
        if self.code is None:
            print("앱이 닫히지 않아 껐음")

    # ---------- 화면 ----------
    def js(self, code: str):
        reply = self.page.command("Runtime.evaluate", expression=code, awaitPromise=True, returnByValue=True)
        if "exceptionDetails" in reply:
            raise RuntimeError(json.dumps(reply["exceptionDetails"], ensure_ascii=False)[:800])
        return reply["result"].get("value")

    def wait_for(self, condition: str, limit: float) -> float:
        start = time.time()
        while not self.js(condition):
            if time.time() - start > limit:
                raise TimeoutError(condition)
            time.sleep(0.2)
        return time.time() - start

    def wait_job(self, limit: float) -> float:
        """돌던 작업이 끝날 때까지"""
        start = time.time()
        time.sleep(0.5)
        while self.js('Scan360.call("job.status").then((s) => s.running)'):
            if time.time() - start > limit:
                raise TimeoutError("작업이 끝나지 않음")
            time.sleep(0.5)
        time.sleep(0.5)
        return time.time() - start

    def click(self, element: str):
        self.js(f"document.getElementById({json.dumps(element)}).click()")

    def text(self, element: str) -> str | None:
        """화면에 보이는 글. 보이지 않으면 None"""
        return self.js(f"((e) => e && e.offsetParent !== null ? e.innerText : null)(document.getElementById({json.dumps(element)}))")

    def answer(self, request: str, value):
        """창을 띄워 고르는 요청(dialog.…)에 대신 답한다"""
        self.js(f"_answer[{json.dumps(request)}] = {json.dumps(value)}")

    def open(self, folder):
        self.js(f'openProject("project.open", {{ dir: {json.dumps(str(folder))} }})')
        time.sleep(1)

    def shot(self, path) -> Path:
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(base64.b64decode(self.page.command("Page.captureScreenshot", format="png")["data"]))
        return path

    def errors(self) -> list[str]:
        return self.js("_errors")

    def log(self, *levels) -> list[str]:
        """작업 기록의 줄. levels를 주면 그 급만 ("WARN", "ERROR")"""
        return self.js(f"[...document.querySelectorAll({json.dumps(', '.join(f'#log .{x}' for x in levels) or '#log > div')})].map((e) => e.textContent)")

    def korean_left(self) -> list[str]:
        """일본어 화면에 남은 한국어 (보이지 않는 것과, 앱이 적어 넣는 입력 칸의 값까지)"""
        return self.js("""(() => { const out = new Set(), walk = document.createTreeWalker(document.body, NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT);
            for (let n = walk.nextNode(); n; n = walk.nextNode()) {
              if ((n.parentElement ?? n).closest("script, style, [translate=no]")) continue;
              if (n.nodeType === Node.TEXT_NODE) { if (/[가-힣]/.test(n.data)) out.add(n.data.trim()); continue; }
              if (n.matches("input[readonly]") && /[가-힣]/.test(n.value)) out.add(`값: ${n.value}`);
              for (const a of ["title", "placeholder", "aria-label", "alt"]) if (/[가-힣]/.test(n.getAttribute(a) ?? "")) out.add(`${a}: ${n.getAttribute(a)}`);
            }
            return [...out]; })()""")
