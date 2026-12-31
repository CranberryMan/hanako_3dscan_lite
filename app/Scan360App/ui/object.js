// 물체 하나를 빙 둘러 찍은 사진 여러 장 → 그 물체만의 3D. 프로젝트를 열면 app.js가 알린다 (이벤트 scan360:object)
// C++: Bridge.cpp의 object.* → Scan360Core/src/Objects.cpp

import { bindJob } from "./job.js";
import { PointCloudViewer } from "./pointcloud.js";
import { PENDING } from "./select.js";
import { fmtCount, fmtTime, stat } from "./stats.js";
import { bindTrim } from "./trim.js";

const $ = (id) => document.getElementById(id);
let project = null;
let state = null;     // object.list: 사진 목록과 단계마다의 결과 + baseUrl
let viewer = null;
let shown = 0;        // 3D 화면에 올린 결과를 만든 때
let editing = null;   // 크게 열어 고치는 사진의 번호
let points = [];      // 물체를 고르려고 누른 점 [{photo, x, y, add}]
let auto = true;      // 자동으로 찾은 점도 쓸지
let expDest = "";     // 비면 기본 폴더 (<프로젝트>\08_export)

const el = (tag, cls, text) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text != null) e.textContent = text;
  return e;
};
const url = (path, made) => `${state.baseUrl}${path}${made ? `?v=${made}` : ""}`;
const inUse = () => state.photos.filter((p) => p.use);
const baseName = (dir) => dir.replace(/[\\/]+$/, "").split(/[\\/]/).pop();

// ---------- 사진 목록 ----------
const BLUR = 0.75;  // 다른 사진의 가운데 값에 견준 또렷함
function status(p) {
  if (!p.use) return ["쓰지 않음", "muted"];
  if (state.align?.missing.includes(p.id)) return ["이어지지 않아 쓰지 못함", "bad"];
  const look = state.mask?.photos?.[p.id];
  if (!look) return ["", ""];
  if (!look.area) return ["물체를 찾지 못함", "bad"];
  if (look.cut) return ["물체가 잘림", "warn"];
  return look.sharp < BLUR ? ["흐린 사진", "warn"] : ["", ""];
}

function drawPhotos() {
  $("objEmpty").hidden = state.photos.length > 0;
  $("objGrid").replaceChildren(...state.photos.map((p) => {
    const picked = !!state.mask?.photos?.[p.id];
    const card = el("figure", p.use ? "" : "off");
    const img = el("img");
    img.src = picked ? url(`01_photos/picked/${p.id}.jpg`, state.mask.made) : url(`01_photos/thumbs/${p.id}.jpg`);
    img.alt = p.name;
    img.loading = "lazy";
    if (picked) {
      img.className = "can";
      img.title = "크게 보고 물체 고치기";
      img.onclick = () => edit(p.id);
    }
    const caption = el("figcaption"), [text, cls] = status(p);
    const use = el("label", "toggle"), box = el("input");
    box.type = "checkbox";
    box.checked = p.use;
    box.onchange = () => change("object.use", { id: p.id, use: box.checked });
    use.append(box, " 쓰기");
    const remove = el("button", "small", "빼기");
    remove.title = "목록과 프로젝트 안의 복사본만 지웁니다. 원래 사진 파일은 그대로입니다";
    remove.onclick = () => change("object.remove", { id: p.id });
    caption.append(el("span", "obj-name", p.name), el("span", `obj-state ${cls}`, text), use, remove);
    card.append(img, caption);
    return card;
  }));
}

async function change(type, payload) {
  try {
    state = await Scan360.call(type, payload);
    draw();
  } catch (e) { job.message(e.message); $("objProgress").hidden = false; }
}

// ---------- 찍은 자리: 위에서 본 그림과 더 잘 나오게 하는 법 ----------
const SIDES = ["앞쪽", "오른쪽 앞", "오른쪽", "오른쪽 뒤", "뒤쪽", "왼쪽 뒤", "왼쪽", "왼쪽 앞"];
const WIDE = 60;  // 사진이 이만큼(도) 비면 그쪽 모양은 어림이다

function drawMap() {
  const a = state.align, svg = $("objMap");
  $("objShots").hidden = !a?.photos.length;
  if (!a?.photos.length) return;
  const part = (tag, attributes) => {
    const e = document.createElementNS("http://www.w3.org/2000/svg", tag);
    for (const [k, v] of Object.entries(attributes)) e.setAttribute(k, v);
    return e;
  };
  // 아래가 앞(첫 사진 쪽). 가장자리는 물체와 같은 높이, 가운데로 갈수록 위에서 내려다본 자리
  const spot = (around, r) => { const t = around * Math.PI / 180; return [100 + r * Math.sin(t), 100 + r * Math.cos(t)].map((v) => v.toFixed(1)); };
  const parts = [part("circle", { cx: 100, cy: 100, r: 86, class: "ring" }), part("circle", { cx: 100, cy: 100, r: 43, class: "ring" }), part("circle", { cx: 100, cy: 100, r: 9, class: "thing" })];
  const { from, size } = a.gap;
  if (size >= WIDE) parts.push(part("path", { d: `M100 100L${spot(from, 86)}A86 86 0 ${size > 180 ? 1 : 0} 0 ${spot(from + size, 86)}Z`, class: "gap" }));
  for (const p of a.photos) {
    const [cx, cy] = spot(p.around, 86 * (1 - Math.max(0, p.above) / 90)), dot = part("circle", { cx, cy, r: 4.5, class: "shot" });
    const title = part("title", {});
    title.textContent = state.photos.find((q) => q.id === p.id)?.name ?? "";
    dot.append(title);
    parts.push(dot);
  }
  const front = part("text", { x: 100, y: 207, "text-anchor": "middle" });
  front.textContent = "앞";
  svg.replaceChildren(...parts, front);
}

function advice() {
  const a = state.align, out = [];
  if (!a) return out;
  const named = (ids) => ids.map((id) => state.photos.find((p) => p.id === id)?.name).filter(Boolean).join(", ");
  if (a.missing.length) out.push(`다른 사진과 이어지지 않아 쓰지 못한 사진 ${a.missing.length}장: ${named(a.missing)}. 그 사이를 잇는 사진을 더 찍어 넣으세요.`);
  if (a.gap.size >= WIDE) out.push(`${SIDES[Math.round(((a.gap.from + a.gap.size / 2) % 360 + 360) % 360 / 45) % 8]} ${Math.round(a.gap.size)}도쯤을 찍지 않아 그쪽 모양은 어림입니다. 물체를 그대로 두고 그쪽에서 더 찍어 넣으세요.`);
  if (a.photos.length < 15) out.push("사진이 적습니다. 20~40장이면 더 또렷해집니다.");
  if (Math.max(...a.photos.map((p) => p.above)) < 25) out.push("위에서 비스듬히 내려다본 사진이 없습니다. 몇 장 넣으면 윗부분이 좋아집니다.");
  if (Math.min(...a.photos.map((p) => p.above)) > 45) out.push("모두 위에서 내려다본 사진입니다. 물체와 비슷한 높이에서 찍은 사진도 넣으면 옆면이 좋아집니다.");
  const looks = Object.entries(state.mask?.photos ?? {});
  const blurred = looks.filter(([, look]) => look.sharp < BLUR).map(([id]) => id);
  if (blurred.length) out.push(`흐린 사진 ${blurred.length}장은 텍스처에 덜 씁니다: ${named(blurred)}`);
  if (inUse().every((p) => p.width * p.height < 5e6)) out.push("사진의 크기가 줄어 있습니다. 메신저로 받은 사진 말고 폰에 있는 원본을 옮겨 넣으면 더 또렷해집니다.");
  return out;
}

// ---------- 화면 전체 ----------
// 사진이나 고른 점을 바꿔 다시 만들어야 하는지
const waiting = () => !!state && inUse().length > 0 && !state.texture?.ready;

function draw() {
  if (!state) return;
  points = state.points.map((p) => ({ ...p }));
  auto = state.auto;
  drawPhotos();
  drawMap();
  $("objAdvice").replaceChildren(...advice().map((text) => el("li", "", text)));
  $("objMissing").hidden = !state.missing;
  $("objMissing").textContent = state.missing ? `필요한 파일이 없습니다. 프로그램 묶음을 통째로 새로 받아 주세요. 없는 파일: ${state.missing}` : "";
  drawWaiting();
  $("objRun").dataset.noSource = inUse().length < 3 || state.missing ? "1" : "";
  $("objRun").textContent = state.texture ? "다시 만들기" : "만들기";
  $("objTime").textContent = inUse().length ? `사진 ${inUse().length}장 · 처음부터 만들면 약 ${Math.max(4, Math.round((200 + inUse().length * 6) / 60))}분` : "";
  $("objExpCard").hidden = $("objResult").hidden = !state.texture;
  $("objTabs").hidden = !state.texture;
  job.refresh();
  if (state.texture) {
    const m = state.mesh, seconds = (state.align?.seconds?.all ?? 0) + (state.mask?.seconds?.all ?? 0) + (m?.seconds?.all ?? 0);
    $("objStats").replaceChildren(
      stat("면 수", fmtCount(state.texture.faces)),
      stat("텍스처", state.texture.atlas?.join("×") ?? "-"),
      stat("쓴 사진", `${m?.photos ?? 0}장`),
      stat("걸린 시간", fmtTime(seconds)));
  }
  if (editing && state.mask?.photos?.[editing]) edit(editing);
  else closeEdit();
}

// 아직 3D에 반영하지 않은 것. 없으면 다시 만들 때 더 좋아지는지
function drawWaiting() {
  const wait = waiting();
  $("objDirty").hidden = !(state.texture && (wait || state.older));
  $("objDirty").classList.toggle("warn", wait);
  $("objDirty").textContent = !wait ? (state.mesh?.refined === null ? "사진에 맞춰 다듬지 못한 모양입니다. 그래픽 카드를 쓰는 다른 프로그램을 끄고 [다시 만들기]를 눌러 보세요."
      : "만드는 방법이 좋아졌습니다. [다시 만들기]를 누르면 더 매끈하고 또렷해집니다.")
    : state.editsOnly ? "다듬은 것을 아직 반영하지 않았습니다. 3D 화면의 [다듬기]에서 [적용]을 누르세요."
    : state.edited && !state.align?.ready ? "사진이 바뀌었습니다. [다시 만들기]를 누르면 찍은 자리를 새로 계산하므로, 다듬은 것은 다시 해야 합니다."
    : "사진이나 고른 물체가 바뀌었습니다. [다시 만들기]를 눌러야 3D에 반영됩니다.";
  $("trimApply").dataset.noSource = state.editsOnly ? "" : "1";
  $("objTrim").dataset.noSource = state.mesh?.ready ? "" : "1";
  $("objTrim").title = state.mesh?.ready ? "지우개와 올가미로 지우고, 구멍을 메우고, 표면을 고릅니다" : "먼저 [다시 만들기]를 누르세요";
  job.refresh();
}

function show(view) {
  if (!state?.texture) view = "photos";
  if (view !== "model") trim.close();
  for (const b of $("objTabs").querySelectorAll("button")) b.classList.toggle("active", b.dataset.view === view);
  $("objPhotos").hidden = view !== "photos";
  $("objModel").hidden = $("objModelBar").hidden = view !== "model";
  if (view === "model") openModel();
}
for (const b of $("objTabs").querySelectorAll("button")) b.onclick = () => show(b.dataset.view);

async function openModel() {
  const msg = $("objViewMsg"), made = state.texture.made;
  if (shown === made) return;
  msg.hidden = false;
  msg.textContent = "3D 화면 준비 중…";
  try {
    viewer ??= new PointCloudViewer($("objCanvas"));
    await viewer.loadTextured(url("07_texture/mesh_view.bin", made), url("07_texture/texture.png", made));
    const at = shown ? viewer.view : null;  // 다시 입힌 것은 보던 자리에서 본다
    viewer.frameTextured(-Math.PI / 2 + 0.35, 0.2);  // 앞에서 조금 비켜선 자리
    if (at) viewer.view = at;
    viewer.setShade(Number($("objShade").value));
    shown = made;
    msg.hidden = true;
  } catch (e) { msg.textContent = `3D 화면을 열 수 없음: ${e.message}`; }
}
$("objShade").onchange = () => viewer?.setShade(Number($("objShade").value));
$("objReset").onclick = () => viewer?.resetView();
const trim = bindTrim({
  view: () => viewer,
  source: () => url("06_splat/runs/object/mesh_view.bin", state.mesh.made),
  changed: (next) => { state = next; drawWaiting(); },
});
$("objTrim").onclick = () => { if (shown) trim.toggle()?.catch((e) => job.message(e.message)); };  // 3D 화면을 다 연 뒤에
$("objReveal").onclick = () => Scan360.call("project.reveal", { path: "07_texture/mesh.obj" }).catch((e) => job.message(e.message));

async function load() {
  const from = project;
  let next = null;
  if (Scan360.available && project) try { next = await Scan360.call("object.list"); } catch (e) { job.message(e.message); }
  if (from !== project) return;
  state = next;
  if (state) draw();
}

// ---------- 고른 물체 고치기 ----------
// 누른 점은 사진 안의 자리(0~1)로 적는다. SAM 2가 그 점으로 물체를 다시 고르고 다른 사진까지 따라간다
function edit(id) {
  editing = id;
  const p = state.photos.find((q) => q.id === id), stage = $("objEditStage"), made = state.mask.made;
  $("objGridPane").hidden = true;
  $("objEdit").hidden = false;
  $("objEditName").textContent = `${p.name} (${state.photos.indexOf(p) + 1}/${state.photos.length})`;
  const view = url(`02_views/photo/${id}.jpg`, state.align.made);
  for (const img of stage.querySelectorAll("img")) if (img.src !== view) img.src = view;
  $("objEditBright").style.maskImage = `url("${url(`03_masks/photo/${id}.jpg.png`, made)}")`;
  stage.style.setProperty("--w", p.width);
  stage.style.setProperty("--h", p.height);
  drawPoints();
}
function closeEdit() {
  editing = null;
  $("objEdit").hidden = true;
  $("objGridPane").hidden = false;
}
const same = () => auto === state.auto && JSON.stringify(points) === JSON.stringify(state.points);

function drawPoints() {
  $("objEditMarks").replaceChildren(...points.filter((p) => p.photo === editing).map((p) => {
    const mark = el("button", p.add ? "add" : "cut", p.add ? "+" : "−");
    mark.style.left = `${p.x * 100}%`;
    mark.style.top = `${p.y * 100}%`;
    mark.title = "누르면 이 점을 지웁니다";
    mark.onclick = (e) => { e.stopPropagation(); points = points.filter((q) => q !== p); drawPoints(); };
    return mark;
  }));
  $("objEditHint").textContent = !auto && !points.some((p) => p.add) ? "만들 물체를 누르세요. 한 장에서 눌러도 다른 사진까지 따라갑니다."
    : "밝은 곳이 고른 물체입니다. 빠진 곳은 누르고, 물체가 아닌 곳은 Shift를 누른 채 누르세요. 한 장에서 고쳐도 다른 사진까지 따라갑니다.";
  $("objEditRun").dataset.noSource = same() || (!auto && !points.some((p) => p.add)) ? "1" : "";
  $("objEditFresh").hidden = !auto && !points.length;
  $("objEditAuto").hidden = auto && !points.length;
  job.refresh();
}
$("objEditStage").onclick = (e) => {
  const r = $("objEditStage").getBoundingClientRect();
  points.push({ photo: editing, x: (e.clientX - r.left) / r.width, y: (e.clientY - r.top) / r.height, add: !e.shiftKey });
  drawPoints();
};
$("objEditFresh").onclick = () => { auto = false; points = []; drawPoints(); };
$("objEditAuto").onclick = () => { auto = true; points = []; drawPoints(); };
$("objEditClose").onclick = closeEdit;
const step = (by) => {
  const ids = state.photos.filter((p) => state.mask?.photos?.[p.id]).map((p) => p.id);
  edit(ids[(ids.indexOf(editing) + by + ids.length) % ids.length]);
};
$("objEditPrev").onclick = () => step(-1);
$("objEditNext").onclick = () => step(1);

// ---------- 실행 ----------
// 어림한 시간의 비율. 물체만 다시 고를 때는 그 단계가 막대 전체를 쓴다
const PICK = [0.18, 0.06, "물체 고르기"];
const stages = {
  add: [0, 1, "사진 넣기"], features: [0, 0.1, "찍은 자리 찾기"], match: [0.1, 0.06, "찍은 자리 찾기"], map: [0.16, 0.01, "찍은 자리 찾기"], views: [0.17, 0.01, "사진 펴기"],
  pick: PICK, depth: [0.24, 0.06, "깊이"], prepare: [0.3, 0.01, "준비"], normals: [0.31, 0.05, "면의 방향"], train: [0.36, 0.5, "모양 만들기"],
  mesh: [0.86, 0.01, "메시"], export: [0.87, 0.005, "메시"], clean: [0.875, 0.005, "메시 다듬기"], refine: [0.88, 0.11, "사진에 맞추기"], texture: [0.99, 0.01, "텍스처"],
};
let asked = "";  // 마지막으로 누른 단추
const job = bindJob({
  job: "object", run: ["objRun", "objAdd", "objEditRun", "trimApply"], lock: ["objTrim"], cancel: "objCancel", progress: "objProgress", bar: "objBar", msg: "objMsg", stages,
  runCall: async (id) => {
    if (id === "trimApply" && trim.pending()) return false;
    asked = id;
    stages.pick = id === "objEditRun" ? [0, 1, "물체 고르기"] : PICK;
    if (id === "trimApply") trim.lock(true);
    else trim.close();
    await trim.saved();
    if (id === "objAdd") return Scan360.call("object.add");
    if (id === "objEditRun") state = await Scan360.call("object.pick", { auto, points });
    try {
      return await Scan360.call("object.run", { faces: Number($("objFaces").value), pickOnly: id === "objEditRun", renew: id === "objRun" });
    } catch (e) { trim.lock(false); throw e; }
  },
  onDone: async (r) => {
    await load();
    if (r.skipped) {  // 사진 넣기
      const skipped = r.skipped.map((s) => `${s.name}: ${s.reason}`);
      job.message([`사진 ${r.photos.length}장이 있습니다. [만들기]를 누르세요`, ...skipped].join(" · "));
    } else if (asked === "objEditRun") {
      job.message("물체를 다시 골랐습니다. 맞으면 [다시 만들기]를 누르세요");
      $("objRun").focus();
    } else if (asked === "trimApply") {
      job.message("다듬은 모양에 텍스처를 입혔습니다 · [내보내기]로 Unity에 가져갈 수 있습니다");
      await openModel();
      trim.close();
    } else {
      job.message("완료 · 아래의 [내보내기]로 Unity에 가져갈 수 있습니다");
      show("model");
    }
    asked = "";
  },
  onStop: () => { trim.lock(false); return load(); },
});
// 끝나기 전에도 찍은 자리와 고른 물체를 보여 준다. 잘못 골랐으면 몇 분 더 기다리지 않고 멈출 수 있게
let stage = "";
if (Scan360.available) Scan360.on("job.progress", (d) => {
  if (d.job !== "object" || d.stage === stage) return;
  stage = d.stage;
  if (["pick", "depth"].includes(stage)) load();
});

// ---------- 내보내기 ----------
function showDest() {
  $("objExpDest").textContent = expDest || (project ? `${project.dir.replace(/\//g, "\\")}\\08_export` : "");
  $("objExpDefault").hidden = !expDest;
}
const formatBoxes = [...$("objExpFormats").querySelectorAll("input")];
const formats = () => formatBoxes.filter((b) => b.checked).map((b) => b.value);
function checkFormats() {  // 하나도 고르지 않으면 내보낼 것이 없다
  $("objExpRun").dataset.noSource = formats().length ? "" : "1";
  expJob.refresh();
}
for (const b of formatBoxes) b.onchange = checkFormats;
function showExport(e) {
  $("objExpReveal").disabled = !e;
  const cm = (v) => (v * 100).toFixed(1);
  $("objExpStats").replaceChildren(...(e ? [
    stat("저장한 곳", e.dest, "wide"),
    stat("파일", (e.files ?? [`${e.name}.unitypackage`]).join(", "), "wide"),
    stat("크기 (폭 × 높이 × 깊이)", `${e.size.map(cm).join(" × ")} cm`, "wide"),
    // 3D 프린터용을 골랐을 때만 있다
    ...("holes" in e ? [stat("구멍", e.holes ? `${e.holes}군데 남음. [다듬기]의 [작은 구멍 모두 메우기]나 [구멍 메우기]로 메운 뒤 다시 내보내세요` : "없음", "wide")] : []),
  ] : []));
}
async function loadExport() {
  let e = null;
  if (Scan360.available && project) try { e = await Scan360.call("texture.export.result"); } catch (error) { console.warn(error); }
  $("objExpName").value = e?.name ?? (project ? baseName(project.dir) : "");
  if (e?.heightCm) $("objExpHeight").value = e.heightCm;
  for (const b of formatBoxes) b.checked = (e?.formats ?? ["unity", "obj"]).includes(b.value);
  checkFormats();
  expDest = e?.root ?? "";
  showDest();
  showExport(e);
}
const expJob = bindJob({
  job: "objectexport", run: ["objExpRun"], cancel: "objExpCancel", progress: "objExpProgress", bar: "objExpBar", msg: "objExpMsg",
  stages: { export: [0, 1, "저장"] },
  runCall: async () => {
    if (trim.pending()) { expJob.message(PENDING); return false; }
    trim.close();
    await trim.saved();
    return Scan360.call("object.export", { name: $("objExpName").value.trim(), heightCm: Number($("objExpHeight").value) || 0, dest: expDest, formats: formats() });
  },
  onDone: async (e) => {
    expJob.message(e.holes ? `저장 완료 · 구멍이 ${e.holes}군데 남아 있어 3D 프린터로는 제대로 나오지 않을 수 있습니다` : "저장 완료");
    showExport(e);
    if (!state.editsOnly) return;  // 적용하지 않은 다듬기가 있었으면 함께 적용했다
    await load();
    if (!$("objModel").hidden) openModel();
  },
});
$("objExpPick").onclick = async () => {
  try {
    const p = await Scan360.call("dialog.pickFolder", { title: "내보낼 폴더 선택" });
    if (p) { expDest = p; showDest(); }
  } catch (e) { expJob.message(e.message); }
};
$("objExpDefault").onclick = () => { expDest = ""; showDest(); };
$("objExpReveal").onclick = () => Scan360.call("texture.export.reveal").catch((e) => expJob.message(e.message));

// ---------- 프로젝트 ----------
window.addEventListener("scan360:object", async (e) => {
  project = e.detail;
  state = null;
  shown = 0;
  closeEdit();
  trim.reset();
  viewer?.clearTextured();
  job.setProject(project);
  expJob.setProject(project);
  $("objInfo").textContent = `프로젝트: ${project.dir}`;
  $("objProgress").hidden = $("objExpProgress").hidden = true;
  await Promise.all([load(), loadExport()]);
  $("objFaces").value = [...$("objFaces").options].some((o) => o.value === String(state?.faces)) ? String(state.faces) : "100000";
  show(state?.texture ? "model" : "photos");
  if (project.files?.length) Scan360.call("object.add", { files: project.files }).catch((error) => job.message(error.message));  // 새로 만들면서 고른 사진
});
