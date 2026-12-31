// 첫 화면, 작업 기록, 페이지 전환, 안내 창
const $ = (id) => document.getElementById(id);

// ---------- 로그 ----------
const MAX_LOG_LINES = 2000;
const logged = { WARN: 0, ERROR: 0 };
function noteLog() {
  $("logNote").textContent = [logged.ERROR ? `오류 ${logged.ERROR}개` : "", logged.WARN ? `주의 ${logged.WARN}개` : ""].filter(Boolean).join(" · ");
  $("logNote").classList.toggle("bad", logged.ERROR > 0);
}
function appendLog(level, line) {
  if (level in logged) { logged[level]++; noteLog(); }
  if (level === "ERROR") $("logPanel").open = true;  // 평소에는 접어 둔다
  const el = document.createElement("div");
  el.className = level;
  el.textContent = line;
  const log = $("log");
  log.appendChild(el);
  while (log.childElementCount > MAX_LOG_LINES) log.firstChild.remove();
  log.scrollTop = log.scrollHeight;
}
Scan360.on("log", (d) => appendLog(d.level, d.line));
$("clearLog").onclick = () => { $("log").textContent = ""; logged.WARN = logged.ERROR = 0; noteLog(); };
$("logPanel").ontoggle = () => { $("log").scrollTop = $("log").scrollHeight; };

// ---------- 화면 크기: Ctrl + / - / 0 (Ctrl+휠은 브라우저가 한다) ----------
window.addEventListener("keydown", (e) => {
  const step = { "+": 1, "=": 1, "-": -1, 0: 0 }[e.key];
  if (!e.ctrlKey || e.altKey || step === undefined) return;
  e.preventDefault();
  Scan360.call("app.zoom", { step }).catch(() => {});
});

// ---------- 페이지 전환 ----------
const openPage = (page) => document.querySelector(`#steps button[data-page="${page}"]`).click();
for (const btn of document.querySelectorAll("#steps button")) {
  btn.onclick = () => {
    document.querySelectorAll("#steps button").forEach((b) => b.classList.toggle("active", b === btn));
    document.querySelectorAll(".page").forEach((p) => p.classList.toggle("active", p.dataset.page === btn.dataset.page));
  };
}

// ---------- 3D 화면이 꺼졌을 때 ----------
// 그래픽 드라이버가 되살아나거나 그래픽 메모리가 모자라면 3D 화면만 꺼진다. 새로 고치면 다시 그린다.
// 이 이벤트는 위로 퍼지지 않으므로 내려오는 길에서 받는다
document.addEventListener("webglcontextlost", () => { if (!$("lostDialog").open) $("lostDialog").showModal(); }, true);
$("lostReload").onclick = () => location.reload();

// ---------- 알려야 할 문제: 갑자기 꺼진 일, 빠진 파일 ----------
function notice(text) {
  const box = document.createElement("div"), close = document.createElement("button");
  box.className = "notice";
  close.className = "small";
  close.textContent = "닫기";
  close.onclick = () => box.remove();
  box.append(text, close);
  $("notices").append(box);
}
$("reportMake").onclick = () => Scan360.call("app.report").then(() => $("reportDialog").showModal()).catch((e) => appendLog("ERROR", e.message));

// ---------- 프로젝트 ----------
function showProject(p) {
  if (!p) return;
  $("hero").hidden = true;
  $("homeTitle").hidden = false;
  $("projectDir").value = p.dir;
  $("projectStatus").textContent = `열린 프로젝트: ${p.dir}`;
  window.dispatchEvent(new CustomEvent("scan360:object", { detail: p }));  // 물체 화면 (object.js)
  openPage("object");
}

async function guarded(fn) {
  try { await fn(); } catch (e) { appendLog("ERROR", e.message); $("projectStatus").textContent = e.message; }
}

// 결과를 저장할 폴더는 사진을 고르거나 이름을 적으면 저절로 정해진다 (Bridge.cpp PlaceFor). 직접 고른 폴더가 비어 있지 않으면 그 안에 새 폴더를 만든다
let picked = "", objectFiles = [];
const showPicked = () => {  // 입력 칸의 값은 lang.js가 바꾸지 않는다
  const text = objectFiles.length ? `사진 ${objectFiles.length}장` : "";
  $("objectFiles").value = Scan360Lang.current === "ja" ? Scan360Lang.translate(text) : text;
};
const place = async () => {
  const name = $("objectName").value;
  $("projectDir").value = picked || name || objectFiles.length ? await Scan360.call("project.place", { name, dir: picked }) : "";
};
const pickObjectFiles = async () => {
  const files = await Scan360.call("dialog.pickPhotos");
  if (!files.length) return;
  objectFiles = files;
  showPicked();
  await place();
};
$("pickObjectFiles").onclick = () => guarded(pickObjectFiles);
let naming = 0;
$("objectName").oninput = () => { clearTimeout(naming); naming = setTimeout(() => guarded(place), 300); };
$("pickDir").onclick = () => guarded(async () => {
  const path = await Scan360.call("dialog.pickFolder");
  if (!path) return;
  picked = path;
  await place();
});
async function openProject(type, payload, files = []) {
  const p = await Scan360.call(type, payload);
  picked = "";
  showProject({ ...p, files });
  await Scan360.call("app.remember", { dir: p.dir }).catch(() => {});
  showRecent().catch(() => {});
}
$("createProject").onclick = () => guarded(async () => {
  if (!objectFiles.length) await pickObjectFiles();
  if (!objectFiles.length) return;
  clearTimeout(naming);
  await place();  // 이름을 막 고쳤을 수 있다
  await openProject("project.create", { dir: $("projectDir").value }, objectFiles);
  objectFiles = [];
  $("objectName").value = "";
  showPicked();
});
$("openProject").onclick = () => guarded(async () => {
  const file = await Scan360.call("dialog.pickProject");
  if (file) await openProject("project.open", { file });
});
async function showRecent() {
  const list = await Scan360.call("app.recent");
  $("recent").hidden = !list.length;
  $("recentList").replaceChildren(...list.map(({ dir }) => {
    const button = document.createElement("button"), name = document.createElement("b"), path = document.createElement("span");
    name.textContent = dir.split(/[\\/]/).filter(Boolean).pop();
    path.textContent = dir;
    path.className = "muted";
    button.append(name, path);
    button.onclick = () => guarded(() => openProject("project.open", { dir }));
    return button;
  }));
}

// ---------- 시작 ----------
(async () => {
  if (!Scan360.available) {
    appendLog("WARN", "WebView2 밖에서 열림: C++ 기능을 쓸 수 없습니다.");
    return;
  }
  const info = await Scan360.call("app.getInfo");
  $("version").textContent = `v${info.version}`;
  // 화면을 새로 고치면 열려 있던 프로젝트가 바로 돌아온다. 물체 화면(모듈)이 준비된 뒤에 알려야 받을 수 있다
  if (document.readyState !== "complete") await new Promise((done) => window.addEventListener("load", done, { once: true }));
  showProject(info.project);
  if (info.openProblem) { appendLog("ERROR", info.openProblem); $("projectStatus").textContent = info.openProblem; }
  if (info.project) await Scan360.call("app.remember", { dir: info.project.dir }).catch(() => {});
  showRecent().catch(() => {});
  if (info.crashed) notice("지난번에 프로그램이 갑자기 꺼졌습니다. 거듭 꺼지면 오른쪽 아래의 [문제 알리기]로 기록을 만들어 보내 주세요.");
  Scan360.call("app.health").then((h) => {
    if (h.broken) notice(`프로그램 파일 ${h.broken}개가 없거나 망가졌습니다 (${h.names}). 프로그램을 끄고, 받은 ZIP을 다시 풀어 덮어쓰세요. 그래도 나오면 전체 ZIP(${info.zip})을 새로 받아야 합니다.`);
  }).catch(() => {});
  appendLog("INFO", `UI 준비됨 (WebView2 ${info.webviewRuntime})`);
})();

// ---------- 사용법, 만든 사람, 오픈소스 (따로 된 문서를 창에 띄운다), 언어 ----------
for (const [button, ko, ja] of [["guideOpen", "guide.html", "guide.ja.html"], ["aboutOpen", "about.html", "about.html#ja"], ["licensesOpen", "licenses.html", "licenses.html#ja"]]) {
  $(button).onclick = () => {
    const frame = document.querySelector("#pageDialog iframe"), page = Scan360Lang.current === "ja" ? ja : ko;
    if (!frame.src.endsWith(`/${page}`)) frame.src = page;
    frame.title = $(button).textContent;
    $("pageDialog").showModal();
  };
}

// 단추에는 바꿀 언어의 이름을 그 언어로 적는다
const showLanguage = () => { $("langSwitch").textContent = Scan360Lang.current === "ja" ? "한국어" : "日本語"; };
$("langSwitch").onclick = () => {
  Scan360Lang.set(Scan360Lang.current === "ja" ? "ko" : "ja");
  showPicked();
  showLanguage();
  Scan360.call("app.setLanguage", { language: Scan360Lang.current }).catch(() => {});
};
showLanguage();
