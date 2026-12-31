// 물체 다듬기의 계산: 붓, 지우기, 고르기, 구멍 메우기.
// 기록(ops)을 처음 메시부터 차례로 다시 적용하면 같은 결과가 나온다. C++ Splat.cpp(MeshSculptor)가 [적용]할 때
// 만든 메시(runs/object/mesh.ply)에 같은 계산을 다시 한다 — 두 곳을 함께 고칠 것.
//
// op (06_splat/sculpt.json의 ops):
//   {op:"raise"|"lower", c, r, s, n}   붓 아래를 n 방향으로 민다 (한 번에 최대 r × 0.1 × s)
//   {op:"flatten", c, r, s, n, d}      평면 n·x = d 쪽으로 당긴다 (거리의 s 비율). 높이 맞추기도 이것
//   {op:"smooth", c, r, s}             이웃 정점 평균 쪽으로 당긴다 (s 비율)
//   {op:"cut", shape:"sphere", c, r}  무게 중심이 구 안인 삼각형을 지운다
//   {op:"cut", shape:"lasso", m, poly} 무게 중심을 m(투영×시점, 열 우선)으로 비춘 화면 위치가 다각형 안인 삼각형 (뒤까지 뚫고). 예전 기록에만 있다
//   {op:"select", add, m, poly, w, h, deep?}  올가미 안의 면을 고른다 (add 1) 또는 고른 것에서 뺀다 (0). 화면을 w×h칸으로 나누어
//                                      맨 앞에 보이는 면만 치고, deep이면 뒤쪽까지
//   {op:"select", add, c, r}           붓으로 고른다 (무게 중심이 구 안인 면)
//   {op:"select", none:1}              고른 것을 모두 푼다
//   {op:"cut", shape:"selected"}       고른 면을 지운다
//   {op:"islands", min}                이어진 덩어리 중 삼각형이 min개보다 적은 것을 지운다 (떠 있는 조각)
//   {op:"fill", p} / {op:"fill", ps:[p…]}  p(들)마다 가장 가까운 경계 정점이 있는 구멍을 메운다 (크기 상관없이. 구멍 고르기는 ps)
//   {op:"fillAll", max}                둘레가 max 이하인 구멍을 모두 메운다
// 붓 감쇠: (1 - (거리/r)²)²
// 구멍 메우기: 경계 고리에서 가운데로 줄어드는 동심 고리를 이웃끼리 꿰맴 (간격 = 테두리 평균 변 길이, 큰 구멍은 새 정점이
//   FILL_BUDGET개쯤 되게 넓힘) → 새 정점만 이웃 평균으로 100번 (테두리 고정, 막처럼 이어짐) → 색도 같은 방식으로 번짐.

const falloff = (t) => (t >= 1 ? 0 : (1 - t * t) * (1 - t * t));
const FILL_BUDGET = 150000;  // 구멍 하나에 새 정점을 대략 이만큼까지 (넘으면 간격을 넓힌다) — Splat.cpp와 같게
const FILL_MAX_RIM = 200000; // 테두리 점이 이보다 많은 고리는 메우지 않는다

export class MeshSculpt {
  #src;  // 처음 메시 (되돌리기용)
  #lassos = new WeakMap();  // 올가미 op → 그때 바뀐 면들. 되돌릴 때마다 처음부터 다시 적용하는데, 한 일의 앞에 있던 일은 바뀌지 않으므로 그대로 쓴다
  // data: viewer.meshData(key) — {vf(정점마다 float 4개: x,y,z,색 rgba 바이트), idx, nrm, nv, nf}. 이 객체를 직접 고친다
  constructor(data) {
    this.d = data;
    this.#src = { vf: data.vf.slice(0, data.nv * 4), idx: data.idx.slice(0, data.nf * 3), nv: data.nv, nf: data.nf };
    this.#init(false);
  }

  // restore: 처음 메시로 되돌린다 (자르기·메우기로 모양이 바뀐 뒤 다시 적용할 때)
  #init(restore) {
    const d = this.d;
    if (restore) {
      d.vf = this.#src.vf.slice();
      d.idx = this.#src.idx.slice();
      d.nv = this.#src.nv;
      d.nf = this.#src.nf;
      d.nrm = new Float32Array(d.nv * 3);
      this.needReload = true;
    }
    d.gidx = d.idx;  // 화면용 삼각형 (자른 삼각형은 0,0,0 — 처음 자를 때 따로 복사)
    this.alive = new Uint8Array(d.nf).fill(1);
    this.sel = new Uint8Array(d.nf);     // 고른 면
    this.selected = 0;                   // 고른 면의 수
    this.selDirty = true;                // 고른 면을 화면에 다시 칠해야 한다
    this.filled = new Uint8Array(d.nv);  // 메우기로 생긴 정점
    this.orig = new Float32Array(d.nv * 3);
    for (let i = 0; i < d.nv; i++) for (let a = 0; a < 3; a++) this.orig[i * 3 + a] = d.vf[i * 4 + a];
    this.#buildTopo();
    this.#buildGrid();
    this.mark = new Uint8Array(d.nv);
    this.maxMove = 0;
    this.changedTopo = false;
    this.loops = null;
    this.dirtyLo = Infinity; this.dirtyHi = -1;
    this.faceLo = Infinity; this.faceHi = -1;
  }

  // 정점 → 삼각형 (CSR)
  #buildTopo() {
    const { idx, nv, nf } = this.d;
    const start = new Uint32Array(nv + 1);
    for (let i = 0; i < nf * 3; i++) start[idx[i] + 1]++;
    for (let i = 0; i < nv; i++) start[i + 1] += start[i];
    const fill = start.slice(0, nv), list = new Uint32Array(nf * 3);
    for (let i = 0; i < nf * 3; i++) list[fill[idx[i]]++] = (i / 3) | 0;
    this.vfStart = start;
    this.vfList = list;
  }

  // 처음 위치로 격자를 만든다 (정점이 움직여도 maxMove만큼 넓혀 찾는다)
  #buildGrid() {
    const { nv } = this.d, o = this.orig;
    const lo = [Infinity, Infinity, Infinity], hi = [-Infinity, -Infinity, -Infinity];
    for (let i = 0; i < nv; i++) for (let a = 0; a < 3; a++) { const v = o[i * 3 + a]; if (v < lo[a]) lo[a] = v; if (v > hi[a]) hi[a] = v; }
    const ext = Math.max(hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-6);
    const n = Math.min(128, Math.max(16, Math.round(Math.cbrt(nv / 4))));
    const cell = ext / n;
    const dim = [0, 1, 2].map((a) => Math.max(1, Math.floor((hi[a] - lo[a]) / cell) + 1));
    const cellOf = (i) => {
      const x = Math.min(dim[0] - 1, Math.floor((o[i * 3] - lo[0]) / cell));
      const y = Math.min(dim[1] - 1, Math.floor((o[i * 3 + 1] - lo[1]) / cell));
      const z = Math.min(dim[2] - 1, Math.floor((o[i * 3 + 2] - lo[2]) / cell));
      return (z * dim[1] + y) * dim[0] + x;
    };
    const cells = dim[0] * dim[1] * dim[2];
    const start = new Uint32Array(cells + 1), ids = new Uint32Array(nv);
    for (let i = 0; i < nv; i++) start[cellOf(i) + 1]++;
    for (let i = 0; i < cells; i++) start[i + 1] += start[i];
    const fill = start.slice(0, cells);
    for (let i = 0; i < nv; i++) ids[fill[cellOf(i)]++] = i;
    this.grid = { lo, cell, dim, start, ids };
  }

  // 지금 위치가 c에서 R 안인 정점마다 fn(v, 거리)
  query(c, R, fn) {
    const { lo, cell, dim, start, ids } = this.grid, P = this.d.vf;
    const reach = R + this.maxMove;
    const a = [0, 1, 2].map((k) => Math.max(0, Math.floor((c[k] - reach - lo[k]) / cell)));
    const b = [0, 1, 2].map((k) => Math.min(dim[k] - 1, Math.floor((c[k] + reach - lo[k]) / cell)));
    const R2 = R * R;
    for (let z = a[2]; z <= b[2]; z++)
      for (let y = a[1]; y <= b[1]; y++)
        for (let x = a[0]; x <= b[0]; x++) {
          const ci = (z * dim[1] + y) * dim[0] + x;
          for (let k = start[ci]; k < start[ci + 1]; k++) {
            const v = ids[k];
            const dx = P[v * 4] - c[0], dy = P[v * 4 + 1] - c[1], dz = P[v * 4 + 2] - c[2];
            const d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= R2) fn(v, Math.sqrt(d2));
          }
        }
  }

  // 이웃 정점 평균 (v가 든 살아 있는 삼각형의 다른 두 정점들 — 안쪽 변은 두 번 세어지지만 C++도 같게 센다)
  #avg(v, out) {
    const P = this.d.vf, idx = this.d.idx;
    let x = 0, y = 0, z = 0, n = 0;
    for (let k = this.vfStart[v]; k < this.vfStart[v + 1]; k++) {
      const fi = this.vfList[k];
      if (!this.alive[fi]) continue;
      const f = fi * 3;
      for (let j = 0; j < 3; j++) {
        const u = idx[f + j];
        if (u === v) continue;
        x += P[u * 4]; y += P[u * 4 + 1]; z += P[u * 4 + 2]; n++;
      }
    }
    if (!n) { out[0] = P[v * 4]; out[1] = P[v * 4 + 1]; out[2] = P[v * 4 + 2]; return; }
    out[0] = x / n; out[1] = y / n; out[2] = z / n;
  }

  // 붓 아래의 평균 법선(감쇠 가중, 단위)과 무게 중심 — 평탄화 평면·올리기 방향을 정할 때
  frameAt(c, r) {
    const P = this.d.vf, N = this.d.nrm;
    const n = [0, 0, 0], m = [0, 0, 0];
    let wsum = 0;
    this.query(c, r, (v, dist) => {
      const w = falloff(dist / r);
      const nl = Math.hypot(N[v * 3], N[v * 3 + 1], N[v * 3 + 2]);
      if (!nl) return;
      for (let a = 0; a < 3; a++) { n[a] += (N[v * 3 + a] / nl) * w; m[a] += P[v * 4 + a] * w; }
      wsum += w;
    });
    if (!wsum) return null;
    const nl = Math.hypot(...n);
    if (nl < 1e-9) return null;
    return { n: n.map((v) => v / nl), center: m.map((v) => v / wsum) };
  }

  apply(op) {
    switch (op.op) {
      case "cut": return this.#cut(op);
      case "select": return this.#select(op);
      case "islands": return this.#islands(op);
      case "fill": return this.#fillAt(op.ps ?? [op.p]);
      case "fillAll": return this.#fillAll(op.max);
    }
    const { c, r, s } = op;
    const vs = [], ws = [];
    this.query(c, r, (v, dist) => { vs.push(v); ws.push(falloff(dist / r)); });
    if (!vs.length) return 0;
    const P = this.d.vf;
    if (op.op === "smooth") {
      const tgt = new Float32Array(vs.length * 3), a = [0, 0, 0];
      for (let k = 0; k < vs.length; k++) { this.#avg(vs[k], a); tgt[k * 3] = a[0]; tgt[k * 3 + 1] = a[1]; tgt[k * 3 + 2] = a[2]; }
      for (let k = 0; k < vs.length; k++) {
        const v = vs[k], w = ws[k] * s;
        for (let j = 0; j < 3; j++) P[v * 4 + j] += (tgt[k * 3 + j] - P[v * 4 + j]) * w;
      }
    } else if (op.op === "raise" || op.op === "lower") {
      const amt = r * 0.1 * s * (op.op === "lower" ? -1 : 1);
      for (let k = 0; k < vs.length; k++) {
        const v = vs[k], w = ws[k] * amt;
        for (let j = 0; j < 3; j++) P[v * 4 + j] += op.n[j] * w;
      }
    } else if (op.op === "flatten") {
      const n = op.n;
      for (let k = 0; k < vs.length; k++) {
        const v = vs[k];
        const h = n[0] * P[v * 4] + n[1] * P[v * 4 + 1] + n[2] * P[v * 4 + 2] - op.d;
        const w = h * s * ws[k];
        for (let j = 0; j < 3; j++) P[v * 4 + j] -= n[j] * w;
      }
    } else {
      return 0;
    }
    this.#touched(vs);
    return vs.length;
  }

  // ---------- 자르기 ----------
  #centroid(f, out) {
    const P = this.d.vf, idx = this.d.idx;
    const a = idx[f * 3] * 4, b = idx[f * 3 + 1] * 4, c = idx[f * 3 + 2] * 4;
    for (let j = 0; j < 3; j++) out[j] = (P[a + j] + P[b + j] + P[c + j]) / 3;
  }

  #kill(faces) {
    if (!faces.length) return 0;
    const d = this.d;
    if (d.gidx === d.idx) d.gidx = d.idx.slice();
    for (const f of faces) {
      this.alive[f] = 0;
      if (this.sel[f]) { this.sel[f] = 0; this.selected--; this.selDirty = true; }
      d.gidx[f * 3] = d.gidx[f * 3 + 1] = d.gidx[f * 3 + 2] = 0;
      if (f < this.faceLo) this.faceLo = f;
      if (f > this.faceHi) this.faceHi = f;
    }
    this.changedTopo = true;
    this.loops = null;
    // 둘레 정점 법선
    const vs = [];
    for (const f of faces) for (let j = 0; j < 3; j++) vs.push(d.idx[f * 3 + j]);
    this.#touched(vs);
    return faces.length;
  }

  // 무게 중심이 c에서 r 안인 면
  #within(c, r) {
    const cen = [0, 0, 0], out = [], seen = new Set(), r2 = r * r;
    this.query(c, r * 1.5, (v) => {
      for (let k = this.vfStart[v]; k < this.vfStart[v + 1]; k++) {
        const f = this.vfList[k];
        if (!this.alive[f] || seen.has(f)) continue;
        seen.add(f);
        this.#centroid(f, cen);
        const dx = cen[0] - c[0], dy = cen[1] - c[1], dz = cen[2] - c[2];
        if (dx * dx + dy * dy + dz * dz <= r2) out.push(f);
      }
    });
    return out.sort((a, b) => a - b);
  }

  #cut(op) {
    const { nf } = this.d, cen = [0, 0, 0], out = [];
    if (op.shape === "sphere") {
      return this.#kill(this.#within(op.c, op.r));
    } else if (op.shape === "selected") {
      for (let f = 0; f < nf; f++) if (this.sel[f]) out.push(f);
    } else if (op.shape === "lasso") {
      const m = op.m, poly = op.poly;
      for (let f = 0; f < nf; f++) {
        if (!this.alive[f]) continue;
        this.#centroid(f, cen);
        const w = m[3] * cen[0] + m[7] * cen[1] + m[11] * cen[2] + m[15];
        if (w <= 1e-9) continue;
        const x = (m[0] * cen[0] + m[4] * cen[1] + m[8] * cen[2] + m[12]) / w;
        const y = (m[1] * cen[0] + m[5] * cen[1] + m[9] * cen[2] + m[13]) / w;
        if (pointInPoly(x, y, poly)) out.push(f);
      }
    }
    return this.#kill(out);
  }

  // ---------- 고르기 ----------
  // 면 번호가 아니라 고른 모양을 적는다. [적용]할 때 C++가 같은 계산으로 다시 고른다
  #select(op) {
    this.selDirty = true;
    if (op.none) {
      const n = this.selected;
      this.sel.fill(0);
      this.selected = 0;
      return n;
    }
    let faces = this.#lassos.get(op);
    if (!faces) {
      faces = Uint32Array.from((op.poly ? this.#lassoed(op) : this.#within(op.c, op.r)).filter((f) => this.sel[f] !== op.add));
      if (op.poly) this.#lassos.set(op, faces);
    }
    for (const f of faces) this.sel[f] = op.add;
    this.selected += op.add ? faces.length : -faces.length;
    return faces.length;
  }

  // 올가미 안의 면. 계산의 순서까지 C++의 Lassoed와 같다
  #lassoed({ m, poly, w: W, h: H, deep = 0 }) {
    const { vf: P, idx, nf } = this.d, out = [];
    const inside = polyCells(poly, W, H), seen = deep ? null : this.#depths(m, W, H);
    const slack = 1 - 3 / (Math.sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]) * H);  // 화면 한 칸 반만큼 뒤까지는 같은 면으로 친다 (자잘하게 팬 곳)
    for (let f = 0; f < nf; f++) {
      if (!this.alive[f]) continue;
      const a = idx[f * 3] * 4, b = idx[f * 3 + 1] * 4, c = idx[f * 3 + 2] * 4;
      const x = (P[a] + P[b] + P[c]) / 3, y = (P[a + 1] + P[b + 1] + P[c + 1]) / 3, z = (P[a + 2] + P[b + 2] + P[c + 2]) / 3;
      const w = m[3] * x + m[7] * y + m[11] * z + m[15];
      if (w <= 1e-9 || m[2] * x + m[6] * y + m[10] * z + m[14] < -w) continue;
      const i = Math.floor(((m[0] * x + m[4] * y + m[8] * z + m[12]) / w * 0.5 + 0.5) * W);
      const j = Math.floor((0.5 - (m[1] * x + m[5] * y + m[9] * z + m[13]) / w * 0.5) * H);
      if (i < 0 || j < 0 || i >= W || j >= H || !inside[j * W + i]) continue;
      if (seen) {  // 둘레 아홉 칸 가운데 가장 먼 것보다도 뒤에 있으면 가려진 것이다
        let far = Infinity;
        for (let q = Math.max(0, j - 1); q <= Math.min(H - 1, j + 1); q++)
          for (let p = Math.max(0, i - 1); p <= Math.min(W - 1, i + 1); p++) if (seen[q * W + p] < far) far = seen[q * W + p];
        if (w * slack * far > 1) continue;
      }
      out.push(f);
    }
    return out;
  }

  // 화면을 W×H칸으로 나누어, 칸마다 맨 앞에 보이는 면까지의 거리를 1/거리로 적는다 (0 = 아무것도 없음)
  #depths(m, W, H) {
    const { vf: P, idx, nv, nf } = this.d, near = new Float32Array(W * H);
    const X = new Float64Array(nv), Y = new Float64Array(nv), I = new Float64Array(nv);  // 화면의 자리, 1/거리 (0 = 눈 뒤)
    for (let v = 0; v < nv; v++) {
      const x = P[v * 4], y = P[v * 4 + 1], z = P[v * 4 + 2], w = m[3] * x + m[7] * y + m[11] * z + m[15];
      if (w <= 1e-9 || m[2] * x + m[6] * y + m[10] * z + m[14] < -w) continue;
      X[v] = ((m[0] * x + m[4] * y + m[8] * z + m[12]) / w * 0.5 + 0.5) * W;
      Y[v] = (0.5 - (m[1] * x + m[5] * y + m[9] * z + m[13]) / w * 0.5) * H;
      I[v] = 1 / w;
    }
    for (let f = 0; f < nf; f++) {
      if (!this.alive[f]) continue;
      const a = idx[f * 3], b = idx[f * 3 + 1], c = idx[f * 3 + 2];
      if (!I[a] || !I[b] || !I[c]) continue;
      const ax = X[a], ay = Y[a], bx = X[b], by = Y[b], cx = X[c], cy = Y[c];
      const x0 = Math.max(0, Math.ceil(Math.min(ax, bx, cx) - 0.5)), x1 = Math.min(W - 1, Math.floor(Math.max(ax, bx, cx) - 0.5));
      const y0 = Math.max(0, Math.ceil(Math.min(ay, by, cy) - 0.5)), y1 = Math.min(H - 1, Math.floor(Math.max(ay, by, cy) - 0.5));
      if (x0 > x1 || y0 > y1) continue;
      const area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
      if (area === 0) continue;
      for (let j = y0; j <= y1; j++)
        for (let i = x0; i <= x1; i++) {
          const x = i + 0.5, y = j + 0.5;
          const p = ((bx - x) * (cy - y) - (by - y) * (cx - x)) / area, q = ((cx - x) * (ay - y) - (cy - y) * (ax - x)) / area, r = 1 - p - q;
          if (p < 0 || q < 0 || r < 0) continue;
          const d = p * I[a] + q * I[b] + r * I[c];
          if (d > near[j * W + i]) near[j * W + i] = d;
        }
    }
    return near;
  }

  // 고른 면의 정점 번호 (세 개씩) — 화면에 색을 덮을 때
  selectedFaces() {
    this.selDirty = false;
    const { idx, nf } = this.d, out = new Uint32Array(this.selected * 3);
    for (let f = 0, n = 0; f < nf; f++) if (this.sel[f]) { out[n++] = idx[f * 3]; out[n++] = idx[f * 3 + 1]; out[n++] = idx[f * 3 + 2]; }
    return out;
  }

  // 떠 있는 조각: 정점을 공유하는 삼각형끼리 한 덩어리
  #islands(op) {
    const { idx, nv, nf } = this.d;
    const parent = new Int32Array(nv);
    for (let i = 0; i < nv; i++) parent[i] = i;
    const find = (x) => { while (parent[x] !== x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };
    const unite = (a, b) => { a = find(a); b = find(b); if (a !== b) { if (a < b) parent[b] = a; else parent[a] = b; } };
    for (let f = 0; f < nf; f++) if (this.alive[f]) { unite(idx[f * 3], idx[f * 3 + 1]); unite(idx[f * 3], idx[f * 3 + 2]); }
    const count = new Uint32Array(nv);
    for (let f = 0; f < nf; f++) if (this.alive[f]) count[find(idx[f * 3])]++;
    const out = [];
    for (let f = 0; f < nf; f++) if (this.alive[f] && count[find(idx[f * 3])] < op.min) out.push(f);
    return this.#kill(out);
  }

  // ---------- 구멍 ----------
  // 경계 고리들: [{verts:[정점…](경계 반변 방향), len(둘레)}]. 경계 반변 = 살아 있는 삼각형의 a→b 중 b→a를 가진 삼각형이 없는 것
  boundaryLoops() {
    if (this.loops) return this.loops;
    const { idx, nf } = this.d, P = this.d.vf;
    const from = [], to = [];
    const hasEdge = (a, b) => {  // a→b를 가진 살아 있는 삼각형이 있나
      for (let k = this.vfStart[a]; k < this.vfStart[a + 1]; k++) {
        const fi = this.vfList[k];
        if (!this.alive[fi]) continue;
        const f = fi * 3;
        for (let j = 0; j < 3; j++) if (idx[f + j] === a && idx[f + (j + 1) % 3] === b) return true;
      }
      return false;
    };
    for (let f = 0; f < nf; f++) {
      if (!this.alive[f]) continue;
      for (let j = 0; j < 3; j++) {
        const a = idx[f * 3 + j], b = idx[f * 3 + (j + 1) % 3];
        if (a === b) continue;
        if (!hasEdge(b, a)) { from.push(a); to.push(b); }
      }
    }
    const out = new Map();  // 정점 → 나가는 경계 반변 번호들
    for (let e = 0; e < from.length; e++) { let l = out.get(from[e]); if (!l) out.set(from[e], (l = [])); l.push(e); }
    const used = new Uint8Array(from.length), loops = [];
    for (let e0 = 0; e0 < from.length; e0++) {
      if (used[e0]) continue;
      const verts = [];
      let e = e0, closed = false;
      while (e >= 0 && !used[e]) {
        used[e] = 1;
        verts.push(from[e]);
        if (to[e] === from[e0]) { closed = true; break; }
        e = (out.get(to[e]) ?? []).find((x) => !used[x]) ?? -1;
      }
      if (!closed || verts.length < 3) continue;
      let len = 0;
      for (let i = 0; i < verts.length; i++) {
        const a = verts[i] * 4, b = verts[(i + 1) % verts.length] * 4;
        len += Math.hypot(P[a] - P[b], P[a + 1] - P[b + 1], P[a + 2] - P[b + 2]);
      }
      loops.push({ verts, len });
    }
    this.loops = loops;
    return loops;
  }

  // 점마다 가장 가까운 경계 정점의 고리를 골라 (같은 고리는 한 번) 한꺼번에 메운다
  #fillAt(ps) {
    const loops = this.boundaryLoops(), P = this.d.vf, pick = new Set();
    for (const p of ps) {
      let best = null, bd = Infinity;
      for (const L of loops)
        for (const v of L.verts) {
          const d = (P[v * 4] - p[0]) ** 2 + (P[v * 4 + 1] - p[1]) ** 2 + (P[v * 4 + 2] - p[2]) ** 2;
          if (d < bd) { bd = d; best = L; }
        }
      if (best) pick.add(best);
    }
    return pick.size ? this.#fill([...pick]) : 0;
  }

  // 화면에서 구멍 고르기: 커서(캔버스 좌표 x,y)에서 maxPx 안에 테두리 변이 지나는 고리 번호 (없으면 -1).
  // info.pos(커서 아래 메시 위치)보다 눈에서 확실히 먼 변은 다른 면에 가려진 것으로 보고 뺀다.
  // 가장 가까운 것과 4px 안으로 비슷한 고리가 여럿이면 둘레가 긴 것 (큰 테두리에 붙은 자잘한 틈보다 큰 구멍을 먼저)
  pickLoop(info, maxPx = 24) {
    const loops = this.boundaryLoops(), P = this.d.vf, m = info.vp;
    const W = info.w, H = info.h;
    const wOf = (x, y, z) => m[3] * x + m[7] * y + m[11] * z + m[15];
    const limW = info.pos ? wOf(...info.pos) * 1.03 + (info.extent ?? 0) * 0.003 : Infinity;
    const near = new Map();  // 고리 → 가장 가까운 거리²
    const lim2 = maxPx * maxPx;
    const sx = new Float64Array(2), sy = new Float64Array(2), sw = new Float64Array(2);
    const proj = (v, k) => {
      const x = P[v * 4], y = P[v * 4 + 1], z = P[v * 4 + 2], w = wOf(x, y, z);
      sw[k] = w;
      if (w <= 1e-6) return false;
      sx[k] = ((m[0] * x + m[4] * y + m[8] * z + m[12]) / w * 0.5 + 0.5) * W;
      sy[k] = (0.5 - (m[1] * x + m[5] * y + m[9] * z + m[13]) / w * 0.5) * H;
      return true;
    };
    for (let li = 0; li < loops.length; li++) {
      const v = loops[li].verts, n = v.length;
      let okPrev = proj(v[n - 1], 0);
      for (let i = 0; i < n; i++) {
        const ok = proj(v[i], 1);
        if (ok && okPrev && Math.min(sw[0], sw[1]) <= limW) {
          // 커서와 변(선분) 사이 거리²
          const ax = sx[0], ay = sy[0], bx = sx[1] - ax, by = sy[1] - ay, px = info.x - ax, py = info.y - ay;
          const L2 = bx * bx + by * by, t = L2 > 0 ? Math.max(0, Math.min(1, (px * bx + py * by) / L2)) : 0;
          const dx = px - bx * t, dy = py - by * t, d2 = dx * dx + dy * dy;
          if (d2 < lim2 && d2 < (near.get(li) ?? Infinity)) near.set(li, d2);
        }
        sx[0] = sx[1]; sy[0] = sy[1]; sw[0] = sw[1]; okPrev = ok;
      }
    }
    let dmin = Infinity;
    for (const d2 of near.values()) dmin = Math.min(dmin, Math.sqrt(d2));
    let best = -1;
    for (const [li, d2] of near)
      if (Math.sqrt(d2) <= dmin + 4 && (best < 0 || loops[li].len > loops[best].len)) best = li;
    return best;
  }

  // 구멍 안쪽을 눌렀을 때: 화면에서 커서를 둘러싼 고리의 번호 (없으면 -1). 커서 아래의 면보다 뒤에 있으면 가려진 것이다. 여럿이면 둘레가 짧은 것
  loopAround(info) {
    const loops = this.boundaryLoops(), P = this.d.vf, m = info.vp;
    const row = (k, x, y, z) => m[k] * x + m[4 + k] * y + m[8 + k] * z + m[12 + k];
    const at = [info.x / info.w * 2 - 1, 1 - info.y / info.h * 2], far = info.pos ? row(3, ...info.pos) : Infinity;
    let best = -1;
    for (let li = 0; li < loops.length; li++) {
      if (best >= 0 && loops[li].len >= loops[best].len) continue;
      let depth = 0;
      const poly = [];
      for (const v of loops[li].verts) {
        const p = [P[v * 4], P[v * 4 + 1], P[v * 4 + 2]], w = row(3, ...p);
        if (w <= 1e-6) break;
        depth += w;
        poly.push([row(0, ...p) / w, row(1, ...p) / w]);
      }
      if (poly.length === loops[li].verts.length && depth / poly.length < far && pointInPoly(...at, poly)) best = li;
    }
    return best;
  }

  // 고리 하나의 점들 (닫힌 선, xyz Float32Array). 첫 점은 fill op의 ps에 넣는 자리
  loopXyz(li) {
    const L = this.boundaryLoops()[li], P = this.d.vf, out = new Float32Array(L.verts.length * 3);
    L.verts.forEach((v, i) => out.set([P[v * 4], P[v * 4 + 1], P[v * 4 + 2]], i * 3));
    return out;
  }

  #fillAll(max) {
    const loops = this.boundaryLoops().filter((L) => L.len <= max);
    return loops.length ? this.#fill(loops) : 0;
  }

  // 고리들을 메운다: 새 정점·삼각형을 모아 한 번에 붙인다. 반환 = 새 삼각형 수
  // 테두리에서 가운데로 줄어드는 동심 고리를 만들고 이웃 고리끼리 꿰맨다 (Splat.cpp Fill과 같은 규칙).
  // 간격 h = 테두리 평균 변 길이 (큰 구멍은 새 정점이 FILL_BUDGET개쯤 되게 넓힘). 고리 수 K = 평균 반지름 / h
  #fill(loops) {
    const d = this.d, P = d.vf, col = new Uint8Array(d.vf.buffer);
    const newPos = [], newCol = [], newTris = [];
    let next = d.nv;
    const posOf = (v) => (v < d.nv ? [P[v * 4], P[v * 4 + 1], P[v * 4 + 2]] : newPos[v - d.nv]);
    const colOf = (v) => (v < d.nv ? [col[v * 16 + 12], col[v * 16 + 13], col[v * 16 + 14]] : newCol[v - d.nv]);
    for (const L of loops) {
      const R = L.verts.slice().reverse();  // 새 삼각형은 경계 반변의 반대 방향을 가져야 한다
      const n = R.length;
      if (n > FILL_MAX_RIM) continue;
      if (n === 3) { newTris.push([R[0], R[1], R[2]]); continue; }
      const BP = R.map(posOf), BC = R.map(colOf);
      const C = [0, 0, 0], bc = [0, 0, 0], N = [0, 0, 0];
      for (let i = 0; i < n; i++) {
        const p = BP[i], q = BP[(i + 1) % n];
        N[0] += (p[1] - q[1]) * (p[2] + q[2]); N[1] += (p[2] - q[2]) * (p[0] + q[0]); N[2] += (p[0] - q[0]) * (p[1] + q[1]);
        for (let a = 0; a < 3; a++) { C[a] += BP[i][a] / n; bc[a] += BC[i][a] / n; }
      }
      // 테두리 위 위치 (둘레 비율 0..1)
      const s = new Float64Array(n + 1);
      for (let i = 0; i < n; i++) s[i + 1] = s[i] + dist3(BP[i], BP[(i + 1) % n]);
      const total = s[n] || 1e-12;
      for (let i = 0; i <= n; i++) s[i] /= total;
      let rAvg = 0;
      for (let i = 0; i < n; i++) rAvg += dist3(BP[i], C) / n;
      const area = Math.max(Math.hypot(...N) / 2, Math.PI * rAvg * rAvg * 0.25);
      const h = Math.max(total / n, Math.sqrt(area / (0.866 * FILL_BUDGET)), 1e-12);
      const K = Math.max(1, Math.min(400, Math.round(rAvg / h)));
      const nb = Math.max(3, Math.min(n, Math.round(total / h)));  // 첫 안쪽 고리의 기준 점 수
      let seg = 0;
      const sample = (t) => {  // 둘레 비율 t의 테두리 점 (위치, 색). t는 늘어나기만 하므로 seg를 이어서 쓴다
        while (seg < n - 1 && s[seg + 1] <= t) seg++;
        const i = seg, f = s[i + 1] > s[i] ? (t - s[i]) / (s[i + 1] - s[i]) : 0, j = (i + 1) % n;
        return [[0, 1, 2].map((a) => BP[i][a] + (BP[j][a] - BP[i][a]) * f), [0, 1, 2].map((a) => BC[i][a] + (BC[j][a] - BC[i][a]) * f)];
      };
      const tris = [];
      // 바깥 고리 A와 안쪽 고리 B를 둘레 비율 순서로 꿰맨다
      const stitch = (A, sA, B, sB) => {
        let i = 0, j = 0;
        const nA = A.length, nB = B.length;
        while (i < nA || j < nB) {
          const na = i < nA ? (i + 1 < nA ? sA[i + 1] : 1) : Infinity, nb2 = j < nB ? (j + 1 < nB ? sB[j + 1] : 1) : Infinity;
          if (na <= nb2) { tris.push([A[i], A[(i + 1) % nA], B[j % nB]]); i++; }
          else { tris.push([A[i % nA], B[(j + 1) % nB], B[j % nB]]); j++; }
        }
      };
      const first = next;
      let A = R, sA = Array.from(s.subarray(0, n));
      for (let k = 1; k < K; k++) {
        const m = Math.round(nb * (1 - k / K));
        if (m < 3) break;
        const t = k / K, B = [], sB = [];
        seg = 0;
        for (let j = 0; j < m; j++) {
          const [p, c] = sample(j / m);
          B.push(next++);
          sB.push(j / m);
          newPos.push([0, 1, 2].map((a) => C[a] + (p[a] - C[a]) * (1 - t)));
          newCol.push([0, 1, 2].map((a) => c[a] * (1 - t) + bc[a] * t));
        }
        stitch(A, sA, B, sB);
        A = B; sA = sB;
      }
      const cv = next++;
      newPos.push(C.slice());
      newCol.push(bc.slice());
      for (let i = 0; i < A.length; i++) tris.push([A[i], A[(i + 1) % A.length], cv]);
      // 새 정점(first..next-1): 이웃 평균으로 100번 막처럼 편다 (색도 함께). 이웃 목록은 CSR, 값은 Float64Array
      const cnt = next - first, deg = new Uint32Array(cnt + 1);
      for (const tr of tris) for (let j = 0; j < 3; j++) if (tr[j] >= first) deg[tr[j] - first + 1] += 2;
      for (let i = 0; i < cnt; i++) deg[i + 1] += deg[i];
      const nbr = new Uint32Array(deg[cnt]), fillAt = deg.slice(0, cnt);
      for (const tr of tris) for (let j = 0; j < 3; j++) {
        const v = tr[j];
        if (v < first) continue;
        nbr[fillAt[v - first]++] = tr[(j + 1) % 3];
        nbr[fillAt[v - first]++] = tr[(j + 2) % 3];
      }
      // 값 배열: 테두리 정점(번호 < first)은 고정이라 바로 읽고, 새 정점은 cur에서 읽는다
      const cur = new Float64Array(cnt * 6), nxt = new Float64Array(cnt * 6);
      for (let i = 0; i < cnt; i++) { const p = newPos[first - d.nv + i], c = newCol[first - d.nv + i]; cur.set([p[0], p[1], p[2], c[0], c[1], c[2]], i * 6); }
      const rim = new Map();
      for (const v of R) { const p = posOf(v), c = colOf(v); rim.set(v, [p[0], p[1], p[2], c[0], c[1], c[2]]); }
      for (let it = 0; it < 100; it++) {
        for (let i = 0; i < cnt; i++) {
          const a = deg[i], b = deg[i + 1], o = i * 6;
          let s0 = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0, s5 = 0;
          for (let k = a; k < b; k++) {
            const u = nbr[k];
            if (u >= first) { const q = (u - first) * 6; s0 += cur[q]; s1 += cur[q + 1]; s2 += cur[q + 2]; s3 += cur[q + 3]; s4 += cur[q + 4]; s5 += cur[q + 5]; }
            else { const q = rim.get(u); s0 += q[0]; s1 += q[1]; s2 += q[2]; s3 += q[3]; s4 += q[4]; s5 += q[5]; }
          }
          const w = 1 / (b - a);
          nxt[o] = s0 * w; nxt[o + 1] = s1 * w; nxt[o + 2] = s2 * w; nxt[o + 3] = s3 * w; nxt[o + 4] = s4 * w; nxt[o + 5] = s5 * w;
        }
        cur.set(nxt);
      }
      for (let i = 0; i < cnt; i++) {
        const o = i * 6;
        newPos[first - d.nv + i] = [cur[o], cur[o + 1], cur[o + 2]];
        newCol[first - d.nv + i] = [cur[o + 3], cur[o + 4], cur[o + 5]];
      }
      for (const tr of tris) newTris.push(tr);
    }
    if (!newTris.length) return 0;
    this.#grow(newPos, newCol, newTris);
    return newTris.length;
  }

  // 정점·삼각형을 붙이고 구조를 다시 만든다
  #grow(newPos, newCol, newTris) {
    const d = this.d, nv0 = d.nv, nf0 = d.nf;
    const nv = nv0 + newPos.length, nf = nf0 + newTris.length;
    const vf = new Float32Array(nv * 4);
    vf.set(d.vf.subarray(0, nv0 * 4));
    const col = new Uint8Array(vf.buffer);
    newPos.forEach((p, i) => {
      const v = nv0 + i;
      vf[v * 4] = p[0]; vf[v * 4 + 1] = p[1]; vf[v * 4 + 2] = p[2];
      const c = newCol[i] ?? [160, 160, 160];
      col[v * 16 + 12] = Math.round(c[0]); col[v * 16 + 13] = Math.round(c[1]); col[v * 16 + 14] = Math.round(c[2]); col[v * 16 + 15] = 255;
    });
    const idx = new Uint32Array(nf * 3);
    idx.set(d.idx.subarray(0, nf0 * 3));
    newTris.forEach((t, i) => idx.set(t, (nf0 + i) * 3));
    let gidx = idx;
    if (d.gidx !== d.idx) { gidx = new Uint32Array(nf * 3); gidx.set(d.gidx.subarray(0, nf0 * 3)); gidx.set(idx.subarray(nf0 * 3), nf0 * 3); }
    const alive = new Uint8Array(nf); alive.set(this.alive); alive.fill(1, nf0);
    const sel = new Uint8Array(nf); sel.set(this.sel);
    const filled = new Uint8Array(nv); filled.set(this.filled); filled.fill(1, nv0);
    const orig = new Float32Array(nv * 3); orig.set(this.orig);
    for (let v = nv0; v < nv; v++) for (let a = 0; a < 3; a++) orig[v * 3 + a] = vf[v * 4 + a];
    const nrm = new Float32Array(nv * 3); nrm.set(d.nrm.subarray(0, nv0 * 3));
    Object.assign(d, { vf, idx, gidx, nrm, nv, nf });
    this.alive = alive; this.sel = sel; this.filled = filled; this.orig = orig;
    this.mark = new Uint8Array(nv);
    this.#buildTopo();
    this.#buildGrid();
    const vs = [];
    for (const t of newTris) vs.push(...t);
    this.#touched(vs);
    this.changedTopo = true;
    this.needReload = true;
    this.loops = null;
  }

  // 움직인 정점: 최대 이동 거리, GPU에 다시 올릴 범위, 둘레 삼각형의 정점 법선 다시 구하기
  #touched(vs) {
    const P = this.d.vf, o = this.orig, N = this.d.nrm, idx = this.d.idx, mark = this.mark;
    const ring = [];
    for (const v of vs) {
      const m = Math.hypot(P[v * 4] - o[v * 3], P[v * 4 + 1] - o[v * 3 + 1], P[v * 4 + 2] - o[v * 3 + 2]);
      if (m > this.maxMove) this.maxMove = m;
      if (!mark[v]) { mark[v] = 1; ring.push(v); }
      for (let k = this.vfStart[v]; k < this.vfStart[v + 1]; k++) {
        const f = this.vfList[k] * 3;
        for (let j = 0; j < 3; j++) { const u = idx[f + j]; if (!mark[u]) { mark[u] = 1; ring.push(u); } }
      }
    }
    for (const u of ring) {
      mark[u] = 0;
      let nx = 0, ny = 0, nz = 0;
      for (let k = this.vfStart[u]; k < this.vfStart[u + 1]; k++) {
        const fi = this.vfList[k];
        if (!this.alive[fi]) continue;
        const f = fi * 3;
        const a = idx[f] * 4, b = idx[f + 1] * 4, c = idx[f + 2] * 4;
        const ux = P[b] - P[a], uy = P[b + 1] - P[a + 1], uz = P[b + 2] - P[a + 2];
        const wx = P[c] - P[a], wy = P[c + 1] - P[a + 1], wz = P[c + 2] - P[a + 2];
        nx += uy * wz - uz * wy; ny += uz * wx - ux * wz; nz += ux * wy - uy * wx;
      }
      N[u * 3] = nx; N[u * 3 + 1] = ny; N[u * 3 + 2] = nz;
      if (u < this.dirtyLo) this.dirtyLo = u;
      if (u > this.dirtyHi) this.dirtyHi = u;
    }
  }

  // 처음 메시로 되돌린 뒤 ops를 차례로 다시 적용 (되돌리기·불러오기)
  replay(ops) {
    const d = this.d;
    if (this.changedTopo || d.nv !== this.#src.nv) {
      this.#init(true);
    } else {
      d.vf.set(this.#src.vf);  // 색 4바이트가 float 칸에 들어 있어, 숫자로 하나씩 옮기면 파란색이 바뀐다
      this.maxMove = 0;
      this.sel.fill(0);
      this.selected = 0;
      this.selDirty = true;
    }
    const { vf, idx, nrm, nv, nf } = d;
    nrm.fill(0);
    for (let i = 0; i < nf * 3; i += 3) {
      const a = idx[i] * 4, b = idx[i + 1] * 4, c = idx[i + 2] * 4;
      const ux = vf[b] - vf[a], uy = vf[b + 1] - vf[a + 1], uz = vf[b + 2] - vf[a + 2];
      const wx = vf[c] - vf[a], wy = vf[c + 1] - vf[a + 1], wz = vf[c + 2] - vf[a + 2];
      const nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
      for (const v of [idx[i], idx[i + 1], idx[i + 2]]) { nrm[v * 3] += nx; nrm[v * 3 + 1] += ny; nrm[v * 3 + 2] += nz; }
    }
    for (const op of ops) this.apply(op);
    this.dirtyLo = 0; this.dirtyHi = this.d.nv - 1;
    this.faceLo = 0; this.faceHi = this.d.nf - 1;
    this.needReload = true;
  }

  // GPU에 다시 올릴 것: {reload} 또는 {v:[lo,hi], f:[lo,hi]}
  takeDirty() {
    const r = this.needReload ? { reload: true } : { v: [this.dirtyLo, this.dirtyHi], f: [this.faceLo, this.faceHi] };
    this.needReload = false;
    this.dirtyLo = Infinity; this.dirtyHi = -1;
    this.faceLo = Infinity; this.faceHi = -1;
    return r;
  }

  // 구멍 테두리 선 (xyz 두 점씩) — 둘레 max 이하만
  loopLines(max) {
    const P = this.d.vf, out = [];
    let count = 0;
    for (const L of this.boundaryLoops()) {
      if (L.len > max) continue;
      count++;
      const v = L.verts;
      for (let i = 0; i < v.length; i++) {
        const a = v[i] * 4, b = v[(i + 1) % v.length] * 4;
        out.push(P[a], P[a + 1], P[a + 2], P[b], P[b + 1], P[b + 2]);
      }
    }
    return { lines: new Float32Array(out), count };
  }
}

const dist3 = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);

// 다각형(화면 정규 좌표)이 덮는 칸. 칸의 가운데가 안에 들면 1. 선이 겹쳐도 안이면 안으로 친다 (끝을 겹쳐 닫을 때가 많다)
function polyCells(poly, W, H) {
  const out = new Uint8Array(W * H);
  for (let j = 0; j < H; j++) {
    const y = 1 - (j + 0.5) / H * 2, at = [];
    for (let a = 0, b = poly.length - 1; a < poly.length; b = a++) {
      const [xa, ya] = poly[a], [xb, yb] = poly[b];
      if ((ya > y) !== (yb > y)) at.push([(xb - xa) * (y - ya) / (yb - ya) + xa, ya > yb ? 1 : -1]);
    }
    at.sort((p, q) => p[0] - q[0]);
    for (let k = 0, turn = 0; k + 1 < at.length; k++) {
      turn += at[k][1];
      if (!turn) continue;
      const from = Math.max(0, Math.ceil((at[k][0] + 1) / 2 * W - 0.5)), to = Math.min(W - 1, Math.floor((at[k + 1][0] + 1) / 2 * W - 0.5));
      if (from <= to) out.fill(1, j * W + from, j * W + to + 1);
    }
  }
  return out;
}

// 저장할 기록: 고르기만 하고 지우지 않은 것은 모양을 바꾸지 않으므로 뺀다. steps(되돌리기가 멈출 자리)도 그에 맞춘다
export function settled(ops, steps = []) {
  const keep = new Uint8Array(ops.length);
  let used = false;  // 뒤에서 이 고르기로 지웠다
  for (let i = ops.length - 1; i >= 0; i--) {
    const o = ops[i];
    if (o.op === "cut" && o.shape === "selected") used = true;
    else if (o.op === "select" && o.none) used = false;
    keep[i] = o.op !== "select" || (used && !o.none) ? 1 : 0;
  }
  const at = new Uint32Array(ops.length + 1);  // 앞에서부터 남는 수
  for (let i = 0; i < ops.length; i++) at[i + 1] = at[i] + keep[i];
  const kept = ops.filter((_, i) => keep[i]);
  return { ops: kept, steps: [...new Set(steps.map((s) => at[s]))].filter((s) => s < kept.length) };
}

function pointInPoly(x, y, poly) {
  let inside = false;
  for (let i = 0, j = poly.length - 1; i < poly.length; j = i++) {
    const [xi, yi] = poly[i], [xj, yj] = poly[j];
    if ((yi > y) !== (yj > y) && x < ((xj - xi) * (y - yi)) / (yj - yi) + xi) inside = !inside;
  }
  return inside;
}
