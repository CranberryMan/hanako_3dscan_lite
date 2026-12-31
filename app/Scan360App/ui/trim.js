// 물체 다듬기 (물체의 3D 화면): 지우개로 문질러 지우거나 올가미로 골라 지우고, 구멍을 메우고, 표면을 고른다.
// 계산은 sculpt.js가 한다. 한 일(ops)만 저장하고 만든 메시는 그대로 둔다.
// [적용]을 누르면 C++(Objects.cpp의 Paint)가 그 메시에 같은 일을 다시 한 뒤 텍스처를 입힌다

import { MeshSculpt, settled } from "./sculpt.js";
import { PENDING, PLUS, selectRow } from "./select.js";

const $ = (id) => document.getElementById(id);
const KEY = "trim";   // 3D 화면에 올린 메시의 이름
const SMALL = 0.3;    // 둘레가 물체 크기의 이만큼보다 짧으면 작은 구멍
const CRUMB = 0.01;   // 전체 면의 이만큼보다 작으면 떨어진 조각
const HOLE = [1, 0.25, 0.85];
// 도구마다 붓의 색과 쓰는 법
const TOOLS = {
  cut: [[1, 0.2, 0.2], "왼쪽 버튼으로 문지르면 닿은 겉면만 지웁니다 (안쪽 면은 그대로)."],
  lasso: [null, "왼쪽 버튼으로 둘러싸면 그 안에 보이는 면이 파랗게 골라집니다. 잘못 고른 곳은 Shift를 누른 채 둘러싸 빼세요."],
  select: [PLUS, "왼쪽 버튼으로 문지른 곳이 파랗게 골라집니다. 잘못 고른 곳은 Shift를 누른 채 문질러 빼세요."],
  fill: [null, "분홍색 선이 구멍의 테두리입니다. 메울 구멍을 누르세요."],
  smooth: [[0.4, 0.85, 1], "울퉁불퉁한 곳을 왼쪽 버튼으로 문지르세요. 누르고만 있어도 계속 부드러워집니다."],
  flatten: [[1, 0.85, 0.25], "왼쪽 버튼으로 문지르면 처음 누른 곳의 면에 맞춰 평평해집니다."],
  raise: [[0.35, 0.9, 0.45], "왼쪽 버튼으로 문지른 곳이 바깥으로 올라옵니다."],
  lower: [[1, 0.6, 0.35], "왼쪽 버튼으로 문지른 곳이 안쪽으로 들어갑니다."],
};
const round = (v) => +v.toFixed(5);
const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];

// view(): 3D 화면. source(): 만든 메시의 주소 (다시 만들면 달라진다). changed(state): 저장하고 받은 물체의 상태
export function bindTrim({ view, source, changed }) {
  let viewer = null, mesh = null, from = "";
  let on = false, busy = false;
  let ops = [], steps = [];  // 한 일, 되돌리기가 멈출 자리
  let cleared = null;        // [처음 모양으로]로 지운 [ops, steps]
  let less = false;          // 이번에 문지르는 것이 빼기인지
  let tool = "cut", last = null, lastTime = 0, plane = null, over = -1, holes = 0;
  let shade = null;          // 다듬기 전의 표면 보기
  let saving = Promise.resolve();

  const say = (text) => { $("trimMsg").textContent = text; };
  const radius = () => viewer.extent * Number($("trimSize").value) / 100;
  const strength = () => Number($("trimStrength").value);
  const choosing = () => tool === "lasso" || tool === "select";

  // ---------- 한 일을 적용하고 저장한다 ----------
  function upload() {
    const d = mesh.takeDirty();
    if (d.reload) viewer.reloadMesh(KEY);
    else { viewer.updateMesh(KEY, ...d.v); viewer.updateFaces(KEY, ...d.f); }
    if (mesh.selDirty) viewer.setSelected(KEY, mesh.selectedFaces());
  }
  let waiting = false;
  function uploadSoon() {  // 한 프레임에 한 번
    if (waiting) return;
    waiting = true;
    requestAnimationFrame(() => { waiting = false; if (mesh) upload(); });
  }
  function act(op) {
    const n = mesh.apply(op);
    if (n) ops.push(op);
    uploadSoon();
    return n;
  }
  function begin() { cleared = null; steps.push(ops.length); }
  function finish() {  // 반환: 달라진 것이 있는지
    if (steps.at(-1) === ops.length) { steps.pop(); return false; }
    settle();
    return true;
  }
  function settle() {
    upload();
    showHoles();
    buttons();
    const kept = settled(ops, steps);
    saving = saving.then(() => Scan360.call("object.edits.save", kept)).then(changed).catch((e) => say(`다듬은 것을 저장하지 못했습니다: ${e.message}`));
  }
  function replay() {
    last = plane = null;
    mesh.replay(ops);
    settle();
  }
  function undo() {
    if (busy) return;
    if (cleared) { [ops, steps] = cleared; cleared = null; }
    else if (ops.length) ops.length = Math.min(ops.length - 1, steps.pop() ?? Infinity);
    else return;
    replay();
    say(TOOLS[tool][1]);
  }

  // ---------- 구멍 ----------
  function showHoles() {
    over = -1;
    viewer.setOverlayPaths(null);
    const { lines, count } = mesh.loopLines(Infinity);
    holes = count;
    viewer.setOverlayLines(lines, HOLE);
  }
  const holeAt = (info) => { const k = mesh.pickLoop({ ...info, extent: viewer.extent }); return k < 0 ? mesh.loopAround(info) : k; };
  const holesLeft = () => (holes ? `뚫린 곳 ${holes}군데(분홍색 선)는 [구멍 메우기]로 막을 수 있습니다.` : "");

  // ---------- 3D 화면의 왼쪽 버튼 ----------
  function brush(at) {
    const c = at.map(round), r = round(radius()), s = strength();
    if (tool === "cut") return { op: "cut", shape: "sphere", c, r };
    if (tool === "select") return { op: "select", add: less ? 0 : 1, c, r };
    if (tool === "smooth") return { op: "smooth", c, r, s };
    if (tool !== "flatten" || !plane) {  // 올리기와 내리기는 붓 아래의 면을 따라간다
      const under = mesh.frameAt(at, r);
      if (!under) return null;
      plane = { n: under.n.map(round), d: +dot(under.n, under.center).toFixed(6) };
    }
    return tool === "flatten" ? { op: "flatten", c, r, s, ...plane } : { op: tool, c, r, s, n: plane.n };
  }
  function dab(at) {
    const op = brush(at);
    if (op) act(op);
    last = at;
    lastTime = performance.now();
  }
  const painter = {
    stroke(at, minus) {
      if (last && Math.hypot(...at.map((v, k) => v - last[k])) < radius() * 0.25) return;
      if (!last) { begin(); less = minus; setBrush(); }
      dab(at);
    },
    hold(at) { if (last && tool !== "cut" && tool !== "select" && performance.now() - lastTime > 45) dab(at); },
    end() {
      if (!last) return;
      last = plane = null;
      less = false;
      setBrush();
      if (finish() && tool === "cut") say(holesLeft());
    },
    outer: () => tool === "cut",  // 지운 자리로 들여다보이는 반대편 벽까지 뚫지 않는다
    minus: () => choosing() && chosen.minus(),
    lasso: () => tool === "lasso",
    lassoEnd(poly, m, { minus, ...size }) {
      begin();
      act({ op: "select", add: minus ? 0 : 1, m, poly, ...size, ...(chosen.deep() && { deep: 1 }) });
      say(finish() ? TOOLS.lasso[1] : minus ? "둘러싼 안에 뺄 것이 없습니다." : "둘러싼 안에 고를 것이 없습니다.");
    },
    screen: () => tool === "fill",
    screenHover(info) {
      const k = info ? holeAt(info) : -1;
      if (k === over) return;
      over = k;
      viewer.setOverlayPaths(k < 0 ? null : [{ xyz: mesh.loopXyz(k), color: "#ffd23c", width: 4 }]);
    },
    screenClick(info) {
      const k = holeAt(info);
      if (k < 0) return say(holes ? "분홍색 선으로 둘러싸인 곳을 누르세요." : "뚫린 곳이 없습니다.");
      const v = mesh.boundaryLoops()[k].verts[0] * 4, P = mesh.d.vf;
      begin();
      act({ op: "fill", ps: [[P[v], P[v + 1], P[v + 2]].map(round)] });
      say(finish() ? "구멍을 메웠습니다." : "이 구멍은 메울 수 없습니다.");
    },
  };

  // ---------- 고른 곳 ----------
  const chosen = selectRow($("trimSelect"), {
    erase() {
      begin();
      const n = act({ op: "cut", shape: "selected" });
      finish();
      say(`${n.toLocaleString()}면을 지웠습니다. ${holesLeft()}`);
    },
    clear() {
      begin();
      act({ op: "select", none: 1 });
      finish();
      say(TOOLS[tool][1]);
    },
    changed: () => viewer && setBrush(),
  });

  // ---------- 도구 막대 ----------
  function buttons() {
    for (const e of $("trimBar").querySelectorAll("button, input")) if (e.id !== "trimApply") e.disabled = busy;  // [적용]은 job.js가 켜고 끈다
    if (busy) return;
    $("trimSelect").hidden = !choosing() && !mesh?.selected;
    chosen.show(mesh?.selected ?? 0);
    $("trimUndo").disabled = !ops.length && !cleared;
    $("trimReset").disabled = !ops.length;
    $("trimSize").disabled = !TOOLS[tool][0];
    $("trimStrength").disabled = !TOOLS[tool][0] || tool === "cut" || tool === "select";
  }
  function setBrush() {
    const color = tool === "select" ? chosen.color(less || chosen.minus()) : TOOLS[tool][0];
    viewer?.setBrush(color && { r: radius(), color });
  }
  function setTool(name) {
    tool = name;
    for (const b of $("trimTools").children) b.classList.toggle("active", b.dataset.tool === tool);
    viewer.setOverlayPaths(null);
    over = -1;
    setBrush();
    buttons();
    say(TOOLS[tool][1]);
  }
  for (const b of $("trimTools").children) b.onclick = () => setTool(b.dataset.tool);
  $("trimSize").oninput = setBrush;
  $("trimUndo").onclick = undo;
  $("trimReset").onclick = () => {
    cleared = [ops, steps];
    ops = [];
    steps = [];
    replay();
    say("처음 만든 모양으로 되돌렸습니다. [되돌리기]를 누르면 다듬은 것이 돌아옵니다.");
  };
  $("trimFillAll").onclick = () => {
    begin();
    act({ op: "fillAll", max: round(viewer.extent * SMALL) });
    const did = finish();
    say(holes ? `${did ? "작은 구멍을 메웠습니다." : "작은 구멍은 없습니다."} 큰 구멍 ${holes}군데는 [구멍 메우기]로 하나씩 누르세요.` : did ? "구멍을 모두 메웠습니다." : "뚫린 곳이 없습니다.");
  };
  $("trimCrumbs").onclick = () => {
    begin();
    const n = act({ op: "islands", min: Math.max(50, Math.round(mesh.alive.reduce((a, b) => a + b, 0) * CRUMB)) });
    say(finish() ? `떨어진 조각을 지웠습니다 (${n.toLocaleString()}면).` : "떨어진 작은 조각이 없습니다.");
  };

  document.addEventListener("keydown", (e) => {
    if (!on || busy || !viewer.canvas.offsetParent || e.target.closest?.("input[type=text], input[type=number], select, textarea")) return;
    if (e.ctrlKey && e.code === "KeyZ") { e.preventDefault(); undo(); return; }
    if (chosen.key(e)) return;
    if (e.ctrlKey || e.altKey || e.metaKey || (e.key !== "[" && e.key !== "]")) return;
    e.preventDefault();
    $("trimSize").value = Number($("trimSize").value) * (e.key === "]" ? 1.25 : 0.8);
    setBrush();
  });

  // ---------- 켜고 끄기 ----------
  async function open() {
    if (on) return;
    viewer = view();
    on = true;
    $("trimBar").hidden = false;
    $("objTrim").classList.add("active");
    viewer.canvas.classList.add("picking");
    if ($("objShade").value === "0") setShade(shade = "1");  // 색만 보면 매끈해졌는지 알 수 없다
    setTool(tool);
    const url = source();
    if (from !== url) {
      busy = true;
      buttons();
      say("다듬을 메시를 여는 중…");
      try {
        const [saved] = await Promise.all([Scan360.call("object.edits"), viewer.loadMesh(url, KEY, { keep: true })]);
        mesh = new MeshSculpt(viewer.meshData(KEY));
        ops = saved.ops;
        steps = ops.length ? saved.steps ?? [] : [];
        cleared = null;
        mesh.replay(ops);
        from = url;
        busy = false;
        setTool(tool);
        if (saved.old) say("사진이 바뀌어 찍은 자리를 새로 계산했기 때문에, 앞서 다듬은 것은 여기에 쓸 수 없습니다. 다시 다듬어 주세요.");
      } catch (e) {
        busy = false;
        close();
        throw e;
      }
      if (!on || source() !== url) return;  // 여는 동안 닫았다
    }
    viewer.useMesh(KEY);
    viewer.hideTextured(true);
    viewer.setPaint(painter);
    upload();
    showHoles();
  }
  function setShade(value) {
    $("objShade").value = value;
    $("objShade").dispatchEvent(new Event("change"));
  }
  function close() {
    if (!on) return;
    on = busy = false;
    last = plane = null;
    $("trimBar").hidden = true;
    $("objTrim").classList.remove("active");
    viewer.canvas.classList.remove("picking");
    viewer.setPaint(null);
    viewer.setBrush(null);
    viewer.setOverlayLines(null);
    viewer.setOverlayPaths(null);
    viewer.hideTextured(false);
    if (shade && $("objShade").value === shade) setShade("0");
    shade = null;
  }
  $("trimClose").onclick = close;

  return {
    open, close,
    toggle: () => (on ? close() : open()),
    // 텍스처를 입히는 동안에는 다듬은 모양을 그대로 보여 주고 손대지 못하게 한다
    lock(yes) {
      if (!on || busy === yes) return;
      busy = yes;
      viewer.setPaint(yes ? null : painter);
      setTool(tool);
      if (yes) say("다듬은 모양에 텍스처를 입히는 중…");
    },
    saved: () => saving,
    pending() {  // 골라 놓고 지우지 않은 곳이 있으면 알리고 참을 돌려준다
      if (!on || !chosen.pending()) return false;
      say(PENDING);
      return true;
    },
    reset() {  // 다른 프로젝트를 열었다
      close();
      viewer?.dropMeshes();
      mesh = null;
      from = "";
    },
  };
}
