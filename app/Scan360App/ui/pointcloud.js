// 물체를 보는 3D 화면 (WebGL2, 외부 라이브러리 없음)
//   텍스처 메시: 07_texture/mesh_view.bin — uint32 면 수, 면 모서리마다 float x,y,z,u,v + uint32 표시. 그림은 texture.png이고 v는 아래가 0
//   다듬을 메시: 06_splat/runs/object/mesh_view.bin — uint32 정점 수, 삼각형 수, 정점(float32 x,y,z + uint8 rgba), 삼각형(uint32 ×3)
// 조작: 오른쪽 드래그 = 돌려 보기, Alt+오른쪽 드래그 = 제자리에서 둘러보기, 휠 클릭 드래그 = 화면 평면으로 옮기기, 휠 = 다가가기,
//   W/S 앞뒤 · A/D 좌우 · Q/E 아래위 (Shift = 빠르게). 왼쪽 버튼은 카메라에 쓰지 않고 다듬기(setPaint)에만 쓴다

// 메시: 정점 색 × 조명(시점 쪽에서 비추는 빛, 양면) 또는 회색 음영(형상 확인용)
const VS_MESH = `#version 300 es
layout(location=0) in vec3 aPos;
layout(location=1) in vec4 aCol;
layout(location=2) in vec3 aNrm;
uniform mat4 uViewProj;
out vec3 vCol;
out vec3 vNrm;
out vec3 vPos;
void main() { gl_Position = uViewProj * vec4(aPos, 1.0); vCol = aCol.rgb; vNrm = aNrm; vPos = aPos; }`;
const FS_MESH = `#version 300 es
precision highp float;
in vec3 vCol;
in vec3 vNrm;
in vec3 vPos;
uniform vec3 uEye;
uniform int uShade;                // 0 = 색, 1 = 색 + 음영, 2 = 회색 음영
uniform vec4 uBrush;               // 붓 위치 xyz, 반지름 (0이면 안 그림)
uniform vec3 uBrushCol;
uniform int uSelected;             // 1 = 고른 면에 빗금을 덮는다
uniform int uInner;                // 1 = 안쪽 면을 어둡게 (겉면만 지우는 붓이 닿지 않는 곳)
uniform int uPick;                 // 1 = 색 대신 월드 좌표를 씀 (칠할 위치 고르기). 넷째 값은 겉면 1, 안쪽 면 2
out vec4 outColor;
void main() {
  if (uPick == 1) { outColor = vec4(vPos, gl_FrontFacing ? 1.0 : 2.0); return; }
  vec3 n = normalize(vNrm);
  vec3 l = normalize(uEye - vPos);
  float d = abs(dot(n, l));
  vec3 base = uShade == 2 ? vec3(0.78) : vCol;
  float k = uShade == 0 ? 1.0 : 0.25 + 0.75 * d;
  vec3 c = base * k;
  if (uBrush.w > 0.0) {
    float bd = distance(vPos, uBrush.xyz);
    if (bd < uBrush.w) c = mix(c, uBrushCol, bd > 0.88 * uBrush.w ? 0.9 : 0.18);
  }
  if (uInner == 1 && !gl_FrontFacing) c *= 0.4;
  if (uSelected == 1) c = mix(c, vec3(0.12, 0.45, 1.0), mod(floor((gl_FragCoord.x + gl_FragCoord.y) / 5.0), 2.0) < 1.0 ? 0.8 : 0.5);
  outColor = vec4(c, 1.0);
}`;
const VS_LINES = `#version 300 es
layout(location=0) in vec3 aPos;
layout(location=1) in vec4 aCol;
uniform mat4 uViewProj;
out vec4 vCol;
void main() { gl_Position = uViewProj * vec4(aPos, 1.0); vCol = aCol; }`;
const FS_LINES = `#version 300 es
precision mediump float;
in vec4 vCol;
out vec4 outColor;
void main() { outColor = vCol; }`;
const VS_TEX = `#version 300 es
layout(location=0) in vec3 aPos;
layout(location=1) in vec2 aUV;
uniform mat4 uViewProj;
out vec2 vUV;
out vec3 vPos;
void main() { gl_Position = uViewProj * vec4(aPos, 1.0); vUV = aUV; vPos = aPos; }`;
const FS_TEX = `#version 300 es
precision highp float;
in vec2 vUV;
in vec3 vPos;
uniform sampler2D uTex;
uniform vec3 uEye;
uniform int uShade;                // 0 = 색, 1 = 색 + 음영, 2 = 회색 음영
out vec4 outColor;
void main() {
  vec3 c = texture(uTex, vec2(vUV.x, 1.0 - vUV.y)).rgb;
  if (uShade == 2) c = vec3(0.78);
  if (uShade != 0) {
    vec3 n = normalize(cross(dFdx(vPos), dFdy(vPos)));
    c *= 0.35 + 0.65 * abs(dot(n, normalize(uEye - vPos)));
  }
  outColor = vec4(c, 1.0);
}`;

function compile(gl, vs, fs) {
  const p = gl.createProgram();
  for (const [type, src] of [[gl.VERTEX_SHADER, vs], [gl.FRAGMENT_SHADER, fs]]) {
    const s = gl.createShader(type);
    gl.shaderSource(s, src);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
    gl.attachShader(p, s);
  }
  gl.linkProgram(p);
  if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p));
  return p;
}

// 열 우선 4×4 행렬
function perspective(fovy, aspect, near, far) {
  const f = 1 / Math.tan(fovy / 2), nf = 1 / (near - far);
  return [f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, (far + near) * nf, -1, 0, 0, 2 * far * near * nf, 0];
}
function lookAt(eye, target, up) {
  const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
  const norm = (v) => { const l = Math.hypot(...v) || 1; return v.map((x) => x / l); };
  const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const z = norm(sub(eye, target)), x = norm(cross(up, z)), y = cross(z, x);
  return [x[0], y[0], z[0], 0, x[1], y[1], z[1], 0, x[2], y[2], z[2], 0, -dot(x, eye), -dot(y, eye), -dot(z, eye), 1];
}
function mul4(a, b) {
  const r = new Array(16).fill(0);
  for (let c = 0; c < 4; c++) for (let rr = 0; rr < 4; rr++) for (let k = 0; k < 4; k++) r[c * 4 + rr] += a[k * 4 + rr] * b[c * 4 + k];
  return r;
}
function niceStep(v) {
  const p = 10 ** Math.floor(Math.log10(v));
  return [1, 2, 5, 10].map((m) => m * p).find((m) => m >= v);
}

export class PointCloudViewer {
  constructor(canvas) {
    this.canvas = canvas;
    const gl = canvas.getContext("webgl2", { antialias: true, powerPreference: "high-performance" });  // 그래픽카드가 둘인 노트북에서는 빠른 쪽으로
    if (!gl) throw new Error("WebGL2를 쓸 수 없음");
    this.gl = gl;
    this.progLines = compile(gl, VS_LINES, FS_LINES);
    this.progMesh = compile(gl, VS_MESH, FS_MESH);
    this.progTex = compile(gl, VS_TEX, FS_TEX);
    this.texMesh = null;     // {vao, vbo, n, tex, lo, hi}
    this.numIndices = 0;     // 다듬을 메시 (loadMesh)
    this.shade = 1;
    this.numLineVerts = 0;
    this.view = { yaw: -2.4, pitch: 0.5, dist: 5, target: [0, 0, 0] };
    this.home = { ...this.view };
    this.brush = null;       // {pos:[x,y,z]|null, r, color:[r,g,b]}
    this.paint = null;       // 다듬는 도구 (setPaint)
    this.#bindInput();
    new ResizeObserver(() => this.draw()).observe(canvas);
  }

  // 메시. 법선은 여기서 정점마다 면 법선을 모아 구한다.
  // key를 주면 GPU에 올린 메시를 그 이름으로 남겨 두어 useMesh(key)로 바로 바꿔 볼 수 있다 (시점은 그대로).
  // opts.keep: 정점·삼각형·법선을 JS에도 남겨 두어 meshData(key)로 고치고 updateMesh로 다시 올릴 수 있게 한다 (다듬기)
  async loadMesh(url, key, opts = {}) {
    const res = await fetch(url);
    if (!res.ok) throw new Error(`메시를 받을 수 없음 (${res.status})`);
    const buf = await res.arrayBuffer();
    const head = new Uint32Array(buf, 0, 2);
    const nv = head[0], nf = head[1];
    const vb = buf.slice(8, 8 + nv * 16);  // 정점마다 float x,y,z + rgba 4바이트
    const vbytes = new Uint8Array(vb);
    const vf = new Float32Array(vb);
    const idx = new Uint32Array(buf.slice(8 + nv * 16, 8 + nv * 16 + nf * 12));
    const nrm = new Float32Array(nv * 3);
    for (let i = 0; i < nf * 3; i += 3) {
      const a = idx[i] * 4, b = idx[i + 1] * 4, c = idx[i + 2] * 4;
      const ux = vf[b] - vf[a], uy = vf[b + 1] - vf[a + 1], uz = vf[b + 2] - vf[a + 2];
      const wx = vf[c] - vf[a], wy = vf[c + 1] - vf[a + 1], wz = vf[c + 2] - vf[a + 2];
      const nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;  // 면적 가중
      for (const v of [idx[i], idx[i + 1], idx[i + 2]]) { nrm[v * 3] += nx; nrm[v * 3 + 1] += ny; nrm[v * 3 + 2] += nz; }
    }
    const gl = this.gl;
    this.meshCache ??= new Map();
    const cachedVaos = new Set([...this.meshCache.values()].map((m) => m.vao));
    if (key != null && this.meshCache.has(key)) {  // 같은 이름을 다시 올리면 예전 것은 버린다
      const old = this.meshCache.get(key).vao;
      cachedVaos.delete(old);
      this.meshCache.delete(key);
      if (old !== this.vaoMesh) gl.deleteVertexArray(old);
    }
    if (this.vaoMesh && !cachedVaos.has(this.vaoMesh)) gl.deleteVertexArray(this.vaoMesh);
    this.vaoMesh = gl.createVertexArray();
    gl.bindVertexArray(this.vaoMesh);
    const vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(gl.ARRAY_BUFFER, vbytes, opts.keep ? gl.DYNAMIC_DRAW : gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 16, 0);
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 4, gl.UNSIGNED_BYTE, true, 16, 12);
    const nbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, nbo);
    gl.bufferData(gl.ARRAY_BUFFER, nrm, opts.keep ? gl.DYNAMIC_DRAW : gl.STATIC_DRAW);
    gl.enableVertexAttribArray(2);
    gl.vertexAttribPointer(2, 3, gl.FLOAT, false, 0, 0);
    const ibo = gl.createBuffer();
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, ibo);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, idx, opts.keep ? gl.DYNAMIC_DRAW : gl.STATIC_DRAW);
    gl.bindVertexArray(null);
    this.numIndices = nf * 3;
    if (key != null) {
      this.meshCache.set(key, {
        vao: this.vaoMesh, n: this.numIndices, vbo, nbo, ibo,
        data: opts.keep ? { vf, idx, nrm, nv, nf } : null,
      });
    }
    this.draw();
    return { vertices: nv, faces: nf };
  }

  // loadMesh(url, key, {keep:true})로 남겨 둔 메시 자료 {vf(정점마다 float 4개: x,y,z,색), idx, nrm, nv, nf}
  meshData(key) { return this.meshCache?.get(key)?.data ?? null; }

  // 정점 lo..hi(포함)의 위치·법선을 GPU에 다시 올린다
  updateMesh(key, lo, hi) {
    const m = this.meshCache?.get(key);
    if (!m?.data || !(hi >= lo)) return;
    const gl = this.gl, d = m.data;
    gl.bindBuffer(gl.ARRAY_BUFFER, m.vbo);
    gl.bufferSubData(gl.ARRAY_BUFFER, lo * 16, d.vf, lo * 4, (hi - lo + 1) * 4);
    gl.bindBuffer(gl.ARRAY_BUFFER, m.nbo);
    gl.bufferSubData(gl.ARRAY_BUFFER, lo * 12, d.nrm, lo * 3, (hi - lo + 1) * 3);
    gl.bindBuffer(gl.ARRAY_BUFFER, null);
    this.draw();
  }

  // loadMesh(url, key)로 올려 둔 메시로 바꾼다 (시점 유지). 없으면 false
  useMesh(key) {
    const m = this.meshCache?.get(key);
    if (!m) return false;
    this.vaoMesh = m.vao;
    this.numIndices = m.n;
    this.draw();
    return true;
  }

  // 올려 둔 메시를 모두 버린다 (결과가 바뀌었을 때)
  dropMeshes() {
    const gl = this.gl;
    const vaos = new Set([...(this.meshCache?.values() ?? [])].flatMap((m) => (m.sel ? [m.vao, m.sel.vao] : [m.vao])));
    if (this.vaoMesh) vaos.add(this.vaoMesh);
    for (const v of vaos) gl.deleteVertexArray(v);
    this.meshCache?.clear();
    this.vaoMesh = null;
    this.numIndices = 0;
    this.draw();
  }

  // 텍스처 메시와 그 그림. 보는 자리는 frameTextured로 정한다
  async loadTextured(binUrl, imageUrl) {
    const res = await fetch(binUrl);
    if (!res.ok) throw new Error(`텍스처 메시를 받을 수 없음 (${res.status})`);
    const buf = await res.arrayBuffer();
    this.clearTextured();
    this.texMesh = this.#uploadTextured(buf);
    await this.setTextureImage(imageUrl);
    return { faces: this.texMesh.n / 3 };
  }
  #uploadTextured(buf) {
    const nf = new Uint32Array(buf, 0, 1)[0];
    const gl = this.gl;
    const vao = gl.createVertexArray();
    gl.bindVertexArray(vao);
    const vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(gl.ARRAY_BUFFER, new Uint8Array(buf, 4, nf * 3 * 24), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 24, 0);
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 2, gl.FLOAT, false, 24, 12);
    gl.bindVertexArray(null);
    const lo = [Infinity, Infinity, Infinity], hi = [-Infinity, -Infinity, -Infinity], at = new DataView(buf, 4);
    for (let i = 0; i < nf * 3; i++) for (let k = 0; k < 3; k++) {
      const v = at.getFloat32(i * 24 + k * 4, true);
      if (v < lo[k]) lo[k] = v;
      if (v > hi[k]) hi[k] = v;
    }
    return { vao, vbo, n: nf * 3, tex: null, lo, hi };
  }

  // 메시가 화면에 꽉 차는 처음 시점
  frameTextured(yaw, pitch) {
    const { lo, hi } = this.texMesh, extent = Math.max(1e-6, Math.hypot(...hi.map((v, k) => v - lo[k])));
    this.extent = extent;
    this.#buildGrid(lo, hi, extent);
    this.view = { yaw, pitch, dist: extent * 1.05, target: hi.map((v, k) => (v + lo[k]) / 2) };
    this.home = { ...this.view, target: [...this.view.target] };
    this.draw();
  }

  // 아틀라스 이미지를 (다시) 올린다. GPU 한도보다 크면 줄여서 올린다. 돌려주는 값 = 올린 크기
  async setTextureImage(url) {
    const mesh = this.texMesh;
    if (!mesh) return null;
    const { tex, size } = await this.#uploadImage(url);
    if (this.texMesh !== mesh) { this.gl.deleteTexture(tex); return null; }  // 받는 동안 다른 메시로 바뀌었다
    if (mesh.tex) this.gl.deleteTexture(mesh.tex);
    mesh.tex = tex;
    this.draw();
    return size;
  }
  async #uploadImage(url) {
    const res = await fetch(url);
    if (!res.ok) throw new Error(`텍스처 이미지를 받을 수 없음 (${res.status})`);
    const blob = await res.blob();
    const gl = this.gl, max = gl.getParameter(gl.MAX_TEXTURE_SIZE);
    let bmp = await createImageBitmap(blob);
    if (bmp.width > max || bmp.height > max) {
      const s = max / Math.max(bmp.width, bmp.height);
      const w = Math.floor(bmp.width * s), h = Math.floor(bmp.height * s);
      bmp.close();
      bmp = await createImageBitmap(blob, { resizeWidth: w, resizeHeight: h, resizeQuality: "high" });
    }
    const tex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, tex);
    gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, gl.RGBA, gl.UNSIGNED_BYTE, bmp);
    gl.generateMipmap(gl.TEXTURE_2D);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    const aniso = gl.getExtension("EXT_texture_filter_anisotropic");
    if (aniso) gl.texParameterf(gl.TEXTURE_2D, aniso.TEXTURE_MAX_ANISOTROPY_EXT, Math.min(8, gl.getParameter(aniso.MAX_TEXTURE_MAX_ANISOTROPY_EXT)));
    gl.bindTexture(gl.TEXTURE_2D, null);
    const size = [bmp.width, bmp.height];
    bmp.close();
    return { tex, size };
  }

  clearTextured() {
    for (const t of [this.texMesh, this.texAside]) if (t) this.#dropTextured(t);
    this.texMesh = this.texAside = null;
    this.draw();
  }
  // 텍스처 메시를 치워 두고 loadMesh로 올린 메시를 보여 준다 (물체 다듬기). 끄면 되돌린다
  hideTextured(on) {
    if (on ? !this.texMesh : !this.texAside) return;
    [this.texMesh, this.texAside] = on ? [null, this.texMesh] : [this.texAside, null];
    this.draw();
  }
  #dropTextured(t) {
    const gl = this.gl;
    gl.deleteVertexArray(t.vao);
    gl.deleteBuffer(t.vbo);
    if (t.tex) gl.deleteTexture(t.tex);
  }

  #drawTextured(vp) {
    const gl = this.gl, p = this.progTex, t = this.texMesh;
    if (!t.tex) return;
    gl.useProgram(p);
    gl.uniformMatrix4fv(gl.getUniformLocation(p, "uViewProj"), false, vp);
    gl.uniform3fv(gl.getUniformLocation(p, "uEye"), this.#eye());
    gl.uniform1i(gl.getUniformLocation(p, "uShade"), this.shade);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, t.tex);
    gl.uniform1i(gl.getUniformLocation(p, "uTex"), 0);
    gl.bindVertexArray(t.vao);
    gl.drawArrays(gl.TRIANGLES, 0, t.n);
    gl.bindVertexArray(null);
  }

  // ---------- 다듬기 ----------
  setBrush(b) { this.brush = b ? { pos: this.brush?.pos ?? null, ...b } : null; this.draw(); }
  // handler: {stroke(pos, minus), hold(pos), end(), minus() → bool, outer() → bool, lasso() → bool, lassoEnd(poly, 투영×시점, {minus, w, h}), screen() → bool, screenHover(info), screenClick(info)}
  //   왼쪽 드래그 = 문지르기. 누르고 있으면 hold가 0.05초마다. Shift를 누르고 시작하거나 minus()가 참이면 stroke에 minus가 참 (고르기에서는 빼기)
  //   outer()가 참이면 면의 안쪽에는 붓이 닿지 않는다 (어둡게 보인다)
  //   lasso()가 참이면 왼쪽 드래그로 올가미를 그리고, 놓을 때 lassoEnd(화면 정규 좌표의 다각형, …)
  //   screen()이 참이면 메시를 문지르지 않고 화면에서 고른다 (구멍 고르기)
  setPaint(handler) { this.paint = handler; if (!handler && this.brush) this.brush.pos = null; this.draw(); }

  // 화면 좌표(clientX, clientY)에 보이는 메시 위치. 없으면 null. outer면 안쪽 면이 보이는 곳도 없는 것으로 친다
  pick(clientX, clientY, outer = false) {
    const gl = this.gl, c = this.canvas, w = c.width, h = c.height, rect = c.getBoundingClientRect();
    const px = Math.floor((clientX - rect.left) / rect.width * w), py = Math.floor(h - (clientY - rect.top) / rect.height * h);
    if (!this.numIndices || px < 0 || py < 0 || px >= w || py >= h || !gl.getExtension("EXT_color_buffer_float")) return null;
    if (!this.pickFbo || this.pickW !== w || this.pickH !== h) {
      if (this.pickFbo) { gl.deleteFramebuffer(this.pickFbo); gl.deleteTexture(this.pickTex); gl.deleteRenderbuffer(this.pickDepth); }
      this.pickTex = gl.createTexture();
      gl.bindTexture(gl.TEXTURE_2D, this.pickTex);
      gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA32F, w, h);
      this.pickDepth = gl.createRenderbuffer();
      gl.bindRenderbuffer(gl.RENDERBUFFER, this.pickDepth);
      gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT24, w, h);
      this.pickFbo = gl.createFramebuffer();
      gl.bindFramebuffer(gl.FRAMEBUFFER, this.pickFbo);
      gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.pickTex, 0);
      gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, this.pickDepth);
      this.pickW = w; this.pickH = h;
    }
    // 위치를 색 대신 그려 그 픽셀 하나만 읽는다
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.pickFbo);
    gl.viewport(0, 0, w, h);
    gl.enable(gl.SCISSOR_TEST);
    gl.scissor(px, py, 1, 1);
    gl.clearBufferfv(gl.COLOR, 0, [0, 0, 0, 0]);
    gl.clear(gl.DEPTH_BUFFER_BIT);
    gl.enable(gl.DEPTH_TEST);
    this.#drawMeshes(this.#viewProj(w, h), true);
    const out = new Float32Array(4);
    gl.readPixels(px, py, 1, 1, gl.RGBA, gl.FLOAT, out);
    gl.disable(gl.SCISSOR_TEST);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    return out[3] > 0 && !(outer && out[3] > 1) ? Array.from(out.subarray(0, 3)) : null;
  }

  // 지금 화면의 투영×시점 행렬 (열 우선 16개). 올가미 자르기 기록용
  viewProjMatrix() {
    const c = this.canvas;
    return Array.from(this.#viewProj(Math.max(1, c.width), Math.max(1, c.height)), (v) => +v.toFixed(7));
  }

  // 고른 면(정점 번호, 세 개씩)에 빗금을 덮는다. 없으면 지운다
  setSelected(key, idx) {
    const gl = this.gl, m = this.meshCache?.get(key);
    if (!m) return;
    if (idx?.length && !m.sel) {
      m.sel = { vao: gl.createVertexArray(), ibo: gl.createBuffer() };
      gl.bindVertexArray(m.sel.vao);
      gl.bindBuffer(gl.ARRAY_BUFFER, m.vbo);
      gl.enableVertexAttribArray(0);
      gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 16, 0);
      gl.enableVertexAttribArray(1);
      gl.vertexAttribPointer(1, 4, gl.UNSIGNED_BYTE, true, 16, 12);
      gl.bindBuffer(gl.ARRAY_BUFFER, m.nbo);
      gl.enableVertexAttribArray(2);
      gl.vertexAttribPointer(2, 3, gl.FLOAT, false, 0, 0);
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.sel.ibo);
      gl.bindVertexArray(null);
    }
    if (m.sel) {
      m.sel.n = idx?.length ?? 0;
      gl.bindVertexArray(m.sel.vao);
      gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, idx ?? new Uint32Array(0), gl.DYNAMIC_DRAW);
      gl.bindVertexArray(null);
    }
    this.draw();
  }

  // 올가미 선 (화면 좌표 목록, null이면 지움) — 캔버스 위에 SVG를 겹친다. minus면 빼는 색으로
  #drawLasso(pts, minus = false) {
    const c = this.canvas;
    if (!this.lassoSvg) {
      const ns = "http://www.w3.org/2000/svg";
      this.lassoSvg = document.createElementNS(ns, "svg");
      this.lassoSvg.style.cssText = "position:fixed;left:0;top:0;width:100vw;height:100vh;pointer-events:none;z-index:50";
      this.lassoPath = document.createElementNS(ns, "polygon");
      this.lassoPath.style.cssText = "stroke-width:1.5;stroke-dasharray:5 3";  // setAttribute("style")는 보안 규칙(CSP)이 막는다
      this.lassoSvg.append(this.lassoPath);
      document.body.append(this.lassoSvg);
    }
    this.lassoSvg.style.display = pts ? "" : "none";
    if (!pts) return;
    this.lassoPath.style.stroke = minus ? "#ff9a2e" : "#4a94ff";
    this.lassoPath.style.fill = minus ? "rgba(255,154,46,0.12)" : "rgba(74,148,255,0.14)";
    this.lassoPath.setAttribute("points", pts.map((p) => p.join(",")).join(" "));
  }

  // 메시 위에 덧그리는 선 (구멍 테두리 등): xyz 두 점씩 Float32Array, 색 [r,g,b]. null이면 지움
  setOverlayLines(xyz, color = [1, 0.2, 0.8]) {
    const gl = this.gl;
    if (!xyz || !xyz.length) { this.overlayCount = 0; this.draw(); return; }
    const n = xyz.length / 3, v = new Float32Array(n * 7);
    for (let i = 0; i < n; i++) v.set([xyz[i * 3], xyz[i * 3 + 1], xyz[i * 3 + 2], color[0], color[1], color[2], 1], i * 7);
    this.vaoOverlay ??= gl.createVertexArray();
    this.vboOverlay ??= gl.createBuffer();
    gl.bindVertexArray(this.vaoOverlay);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.vboOverlay);
    gl.bufferData(gl.ARRAY_BUFFER, v, gl.DYNAMIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 28, 0);
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 4, gl.FLOAT, false, 28, 12);
    gl.bindVertexArray(null);
    this.overlayCount = n;
    this.draw();
  }

  // 굵게 강조할 닫힌 선들 (구멍 고르기: 마우스 아래·고른 구멍). [{xyz: Float32Array(닫힌 고리 점들), color: "#rrggbb", width}]
  // 화면 좌표 SVG로 그리므로 굵기를 줄 수 있고, 시점이 바뀔 때마다 다시 투영한다 (가림은 따지지 않음)
  setOverlayPaths(paths) { this.overlayPaths = paths?.length ? paths : null; this.#drawPaths(); }

  #drawPaths() {
    const c = this.canvas;
    if (!this.overlayPaths) { if (this.pathSvg) this.pathSvg.style.display = "none"; return; }
    const ns = "http://www.w3.org/2000/svg";
    if (!this.pathSvg) {
      this.pathSvg = document.createElementNS(ns, "svg");
      this.pathSvg.style.cssText = "position:fixed;left:0;top:0;width:100vw;height:100vh;pointer-events:none;z-index:40";
      document.body.append(this.pathSvg);
    }
    const r = c.getBoundingClientRect();
    if (!c.offsetParent || !r.width) { this.pathSvg.style.display = "none"; return; }
    this.pathSvg.style.display = "";
    this.pathSvg.style.clipPath = `inset(${r.top}px ${innerWidth - r.right}px ${innerHeight - r.bottom}px ${r.left}px)`;
    const m = this.viewProjMatrix();
    const els = this.overlayPaths.map((p) => {
      const n = p.xyz.length / 3;
      let d = "", pen = false;
      for (let i = 0; i <= n; i++) {
        const k = (i % n) * 3, x = p.xyz[k], y = p.xyz[k + 1], z = p.xyz[k + 2];
        const w = m[3] * x + m[7] * y + m[11] * z + m[15];
        if (w <= 1e-6) { pen = false; continue; }
        const sx = r.left + ((m[0] * x + m[4] * y + m[8] * z + m[12]) / w * 0.5 + 0.5) * r.width;
        const sy = r.top + (0.5 - (m[1] * x + m[5] * y + m[9] * z + m[13]) / w * 0.5) * r.height;
        d += `${pen ? "L" : "M"}${sx.toFixed(1)} ${sy.toFixed(1)}`;
        pen = true;
      }
      const el = document.createElementNS(ns, "path");
      el.setAttribute("d", d);
      el.style.cssText = `fill:none;stroke:${p.color};stroke-width:${p.width ?? 3};stroke-linejoin:round;opacity:0.95`;
      return el;
    });
    this.pathSvg.replaceChildren(...els);
  }

  // 화면 고르기용 정보: 캔버스 안 좌표, 크기, 시점 행렬, 마우스 아래 메시 위치(없으면 null)
  #screenInfo(e) {
    const r = this.canvas.getBoundingClientRect();
    return { x: e.clientX - r.left, y: e.clientY - r.top, w: r.width, h: r.height, vp: this.viewProjMatrix(), pos: this.pick(e.clientX, e.clientY) };
  }

  // 삼각형 fa..fb(포함)를 data.gidx(없으면 idx)에서 다시 올린다 (자른 삼각형은 0,0,0)
  updateFaces(key, fa, fb) {
    const m = this.meshCache?.get(key);
    if (!m?.data || !(fb >= fa)) return;
    const gl = this.gl, src = m.data.gidx ?? m.data.idx;
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.ibo);
    gl.bufferSubData(gl.ELEMENT_ARRAY_BUFFER, fa * 12, src, fa * 3, (fb - fa + 1) * 3);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, null);
    this.draw();
  }

  // 정점·삼각형 수가 바뀌었을 때 (구멍 메우기) 통째로 다시 올린다
  reloadMesh(key) {
    const m = this.meshCache?.get(key);
    if (!m?.data) return;
    const gl = this.gl, d = m.data;
    gl.bindVertexArray(null);
    gl.bindBuffer(gl.ARRAY_BUFFER, m.vbo);
    gl.bufferData(gl.ARRAY_BUFFER, d.vf.subarray(0, d.nv * 4), gl.DYNAMIC_DRAW);
    gl.bindBuffer(gl.ARRAY_BUFFER, m.nbo);
    gl.bufferData(gl.ARRAY_BUFFER, d.nrm.subarray(0, d.nv * 3), gl.DYNAMIC_DRAW);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.ibo);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, (d.gidx ?? d.idx).subarray(0, d.nf * 3), gl.DYNAMIC_DRAW);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, null);
    m.n = d.nf * 3;
    if (this.vaoMesh === m.vao) this.numIndices = m.n;
    this.draw();
  }

  #viewProj(w, h) {
    const near = Math.max(this.view.dist * 0.01, this.extent * 1e-4);
    return mul4(perspective(Math.PI / 3, w / h, near, this.view.dist + this.extent * 4), lookAt(this.#eye(), this.view.target, [0, 0, 1]));
  }

  #drawMeshes(vp, pick) {
    const gl = this.gl, p = this.progMesh;
    const u = (name) => gl.getUniformLocation(p, name);
    gl.useProgram(p);
    gl.uniformMatrix4fv(u("uViewProj"), false, vp);
    gl.uniform3fv(u("uEye"), this.#eye());
    gl.uniform1i(u("uShade"), this.shade);
    gl.uniform1i(u("uPick"), pick ? 1 : 0);
    const b = this.brush;
    gl.uniform4fv(u("uBrush"), !pick && this.paint && b?.pos ? [...b.pos, b.r] : [0, 0, 0, 0]);
    gl.uniform3fv(u("uBrushCol"), b?.color ?? [1, 1, 1]);
    gl.uniform1i(u("uInner"), this.paint?.outer?.() ? 1 : 0);
    gl.uniform1i(u("uSelected"), 0);
    gl.bindVertexArray(this.vaoMesh);
    gl.drawElements(gl.TRIANGLES, this.numIndices, gl.UNSIGNED_INT, 0);
    const sel = !pick && [...(this.meshCache?.values() ?? [])].find((m) => m.vao === this.vaoMesh)?.sel;
    if (sel?.n) {  // 같은 면을 같은 셰이더로 한 번 더 그리므로 깊이가 똑같다
      gl.uniform1i(u("uSelected"), 1);
      gl.depthFunc(gl.LEQUAL);
      gl.bindVertexArray(sel.vao);
      gl.drawElements(gl.TRIANGLES, sel.n, gl.UNSIGNED_INT, 0);
      gl.depthFunc(gl.LESS);
    }
    gl.bindVertexArray(null);
  }

  // 바닥 격자
  #buildGrid(lo, hi, extent) {
    const v = [];  // x,y,z,r,g,b,a
    const push = (p, c) => v.push(p[0], p[1], p[2], ...c);
    const step = niceStep(extent / 12);
    const gz = lo[2];
    const gx0 = Math.floor(lo[0] / step) * step, gx1 = Math.ceil(hi[0] / step) * step;
    const gy0 = Math.floor(lo[1] / step) * step, gy1 = Math.ceil(hi[1] / step) * step;
    const gc = [0.35, 0.38, 0.45, 0.35];
    for (let x = gx0; x <= gx1 + 1e-9; x += step) { push([x, gy0, gz], gc); push([x, gy1, gz], gc); }
    for (let y = gy0; y <= gy1 + 1e-9; y += step) { push([gx0, y, gz], gc); push([gx1, y, gz], gc); }
    const gl = this.gl;
    if (this.vaoLines) gl.deleteVertexArray(this.vaoLines);
    this.vaoLines = gl.createVertexArray();
    gl.bindVertexArray(this.vaoLines);
    const vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(v), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 28, 0);
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 4, gl.FLOAT, false, 28, 12);
    gl.bindVertexArray(null);
    this.numLineVerts = v.length / 7;
  }

  resetView() { this.view = { ...this.home, target: [...this.home.target] }; this.draw(); }

  setShade(mode) { this.shade = mode; this.draw(); }

  #eye() {
    const { yaw, pitch, dist, target } = this.view;
    return [target[0] + dist * Math.cos(pitch) * Math.cos(yaw), target[1] + dist * Math.cos(pitch) * Math.sin(yaw), target[2] + dist * Math.sin(pitch)];
  }

  draw() {
    if (this.raf) return;
    this.raf = requestAnimationFrame(() => { this.raf = 0; this.#render(); });
  }

  #render() {
    const gl = this.gl, c = this.canvas;
    const dpr = window.devicePixelRatio || 1;
    const w = Math.max(1, Math.round(c.clientWidth * dpr)), h = Math.max(1, Math.round(c.clientHeight * dpr));
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
    gl.viewport(0, 0, w, h);
    gl.clearColor(0.063, 0.067, 0.082, 1);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    if (!this.numIndices && !this.texMesh) return;
    gl.enable(gl.DEPTH_TEST);
    const vp = this.#viewProj(w, h);
    if (this.texMesh) this.#drawTextured(vp);
    else this.#drawMeshes(vp, false);
    gl.useProgram(this.progLines);
    gl.uniformMatrix4fv(gl.getUniformLocation(this.progLines, "uViewProj"), false, vp);
    gl.enable(gl.BLEND);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
    gl.bindVertexArray(this.vaoLines);
    gl.drawArrays(gl.LINES, 0, this.numLineVerts);
    if (this.overlayCount) {
      gl.disable(gl.DEPTH_TEST);
      gl.bindVertexArray(this.vaoOverlay);
      gl.drawArrays(gl.LINES, 0, this.overlayCount);
      gl.enable(gl.DEPTH_TEST);
    }
    gl.disable(gl.BLEND);
    gl.bindVertexArray(null);
    if (this.overlayPaths) this.#drawPaths();
  }

  // 앞(바라보는 쪽) 단위 벡터, 오른쪽(수평), 위(+Z)
  #axes() {
    const { yaw, pitch } = this.view;
    return {
      f: [-Math.cos(pitch) * Math.cos(yaw), -Math.cos(pitch) * Math.sin(yaw), -Math.sin(pitch)],
      r: [-Math.sin(yaw), Math.cos(yaw), 0],
      u: [-Math.sin(pitch) * Math.cos(yaw), -Math.sin(pitch) * Math.sin(yaw), Math.cos(pitch)],
    };
  }

  // WASD 걷기: 누르고 있는 동안 프레임마다 시점 중심째 옮긴다 (눈과 중심이 함께 움직임)
  #startMove() {
    if (this.moveRaf) return;
    let last = performance.now();
    const step = (now) => {
      if (!this.keys.size) { this.moveRaf = 0; return; }
      const dt = Math.min(0.05, (now - last) / 1000);
      last = now;
      const speed = (this.extent ?? 1) * 0.25 * (this.fast ? 3 : 1) * dt;
      const { f, r } = this.#axes();
      const k = this.keys, m = [0, 0, 0];
      const add = (v, s) => { for (let i = 0; i < 3; i++) m[i] += v[i] * s; };
      if (k.has("KeyW")) add(f, 1);
      if (k.has("KeyS")) add(f, -1);
      if (k.has("KeyD")) add(r, 1);
      if (k.has("KeyA")) add(r, -1);
      if (k.has("KeyE")) add([0, 0, 1], 1);
      if (k.has("KeyQ")) add([0, 0, 1], -1);
      for (let i = 0; i < 3; i++) this.view.target[i] += m[i] * speed;
      this.draw();
      this.moveRaf = requestAnimationFrame(step);
    };
    this.moveRaf = requestAnimationFrame(step);
  }

  #bindInput() {
    const c = this.canvas;
    let drag = null;  // {mode: "paint" | "lasso" | "orbit" | "look" | "pan", …}
    c.addEventListener("contextmenu", (e) => e.preventDefault());
    c.addEventListener("mousedown", (e) => { if (e.button === 1) e.preventDefault(); });  // 휠 클릭 자동 스크롤 막기
    // 다듬는 붓: 마우스 아래 위치는 한 프레임에 한 번만 구한다
    let pendingPick = null;
    const pickLater = (e, then) => {
      const first = !pendingPick;
      pendingPick = { x: e.clientX, y: e.clientY, then };
      if (!first) return;
      requestAnimationFrame(() => {
        const q = pendingPick;
        pendingPick = null;
        const pos = this.pick(q.x, q.y, this.paint?.outer());
        if (this.brush) this.brush.pos = pos;
        if (pos) q.then?.(pos);
        this.draw();
      });
    };
    c.addEventListener("pointerdown", (e) => {
      if (drag) return;
      if (e.button === 0) {
        if (!this.paint) return;  // 왼쪽은 카메라에 쓰지 않는다
        if (this.paint.screen?.()) { this.paint.screenClick?.(this.#screenInfo(e), e); return; }  // 화면에서 고르기 (구멍 고르기)
        const minus = e.shiftKey || !!this.paint.minus?.();
        c.setPointerCapture(e.pointerId);
        if (this.paint.lasso?.()) {  // 올가미: 화면에 다각형을 그린다
          drag = { mode: "lasso", minus, pts: [[e.clientX, e.clientY]] };
          this.#drawLasso(drag.pts, minus);
          return;
        }
        drag = { mode: "paint", minus, cx: e.clientX, cy: e.clientY };
        pickLater(e, (p) => this.paint?.stroke(p, minus));
        // 누르고만 있어도 계속 반응 (다듬기 붓): 0.05초마다 그 자리에 다시
        if (this.paint.hold) {
          const d = drag;
          d.timer = setInterval(() => {
            if (drag !== d) return clearInterval(d.timer);
            pickLater({ clientX: d.cx, clientY: d.cy }, (p) => this.paint?.hold(p));
          }, 50);
        }
        return;
      }
      if (e.button !== 1 && e.button !== 2) return;
      drag = { mode: e.button === 1 ? "pan" : e.altKey ? "look" : "orbit", x: e.clientX, y: e.clientY };
      c.setPointerCapture(e.pointerId);
    });
    c.addEventListener("pointerleave", () => {
      if (this.paint?.screen?.() && !drag) this.paint.screenHover?.(null);
      if (this.brush?.pos && !drag) { this.brush.pos = null; this.draw(); }
    });
    let pendingHover = null;
    c.addEventListener("pointermove", (e) => {
      if (drag?.mode === "lasso") {
        const l = drag.pts[drag.pts.length - 1];
        if (Math.hypot(e.clientX - l[0], e.clientY - l[1]) > 4) { drag.pts.push([e.clientX, e.clientY]); this.#drawLasso(drag.pts, drag.minus); }
        return;
      }
      if (this.paint?.screen?.() && !drag) {  // 화면에서 고르기: 마우스 아래 강조 (한 프레임에 한 번)
        const first = !pendingHover;
        pendingHover = { clientX: e.clientX, clientY: e.clientY };
        if (first) requestAnimationFrame(() => { const q = pendingHover; pendingHover = null; this.paint?.screenHover?.(this.#screenInfo(q)); });
        return;
      }
      if (this.paint && (!drag || drag.mode === "paint")) {
        if (drag) { drag.cx = e.clientX; drag.cy = e.clientY; }
        const minus = drag?.minus;
        pickLater(e, drag ? (p) => this.paint?.stroke(p, minus) : null);
        return;
      }
      if (!drag || drag.mode === "paint") return;
      const dx = e.clientX - drag.x, dy = e.clientY - drag.y;
      drag.x = e.clientX; drag.y = e.clientY;
      if (drag.mode === "pan") {
        // 화면 평면에서 이동 (거리에 비례). 장면이 마우스를 따라오도록 시점 중심은 반대로
        const k = this.view.dist * 2 * Math.tan(Math.PI / 6) / c.clientHeight;
        const { r, u } = this.#axes();
        for (let i = 0; i < 3; i++) this.view.target[i] -= (dx * r[i] - dy * u[i]) * k;
      } else if (drag.mode === "orbit") {
        this.view.yaw -= dx * 0.008;
        this.view.pitch = Math.max(-1.5, Math.min(1.5, this.view.pitch + dy * 0.008));
      } else {
        // 제자리에서 둘러보기: 눈은 그대로 두고 바라보는 방향만 돌린다
        const eye = this.#eye();
        this.view.yaw -= dx * 0.005;
        this.view.pitch = Math.max(-1.5, Math.min(1.5, this.view.pitch + dy * 0.005));
        const { f } = this.#axes();
        this.view.target = eye.map((v, i) => v + f[i] * this.view.dist);
      }
      this.draw();
    });
    const end = () => {
      if (drag?.timer) clearInterval(drag.timer);
      if (drag?.mode === "paint") this.paint?.end?.();
      if (drag?.mode === "lasso") {
        this.#drawLasso(null);
        if (drag.pts.length >= 3) {
          const r = c.getBoundingClientRect();
          const poly = drag.pts.map(([x, y]) => [+((x - r.left) / r.width * 2 - 1).toFixed(5), +(1 - (y - r.top) / r.height * 2).toFixed(5)]);
          const k = Math.min(1, 1200 / Math.max(c.width, c.height));  // 가려진 면을 가리는 칸 수. 화면의 점보다 촘촘할 필요는 없다
          this.paint?.lassoEnd?.(poly, this.viewProjMatrix(), { minus: drag.minus, w: Math.round(c.width * k), h: Math.round(c.height * k) });
        }
      }
      drag = null;
    };
    c.addEventListener("pointerup", end);
    c.addEventListener("pointercancel", end);
    c.addEventListener("wheel", (e) => {
      if (e.ctrlKey) return;  // Ctrl+휠은 UI 배율 (WebView2가 처리)
      e.preventDefault();
      const ext = this.extent ?? 1;
      const dy = Math.max(-120, Math.min(120, e.deltaY));  // 한 칸(100) ≈ 5%, Shift면 3배
      const nd = this.view.dist * Math.exp(dy * 0.0005 * (e.shiftKey ? 3 : 1));
      if (nd < ext * 0.02) {
        // 시점 중심에 거의 닿으면 중심째 앞으로 간다 (멈추지 않고 계속 다가감)
        const { f } = this.#axes();
        const s = this.view.dist - nd;
        for (let i = 0; i < 3; i++) this.view.target[i] += f[i] * s;
      } else {
        this.view.dist = Math.min(ext * 10, nd);
      }
      this.draw();
    }, { passive: false });

    // 키보드: 이 뷰어가 화면에 보이고 글자 입력 칸에 있지 않을 때만
    this.keys = new Set();
    const MOVE = new Set(["KeyW", "KeyA", "KeyS", "KeyD", "KeyQ", "KeyE"]);
    const visible = () => c.isConnected && c.offsetParent !== null && c.clientWidth > 0;
    document.addEventListener("keydown", (e) => {
      if (!MOVE.has(e.code) || e.ctrlKey || e.altKey || e.metaKey) return;
      if (e.target.closest?.("input[type=text], input[type=number], textarea, select, [contenteditable]")) return;
      if (!visible() || !(this.numIndices || this.texMesh)) return;
      e.preventDefault();
      this.keys.add(e.code);
      this.fast = e.shiftKey;
      this.#startMove();
    });
    document.addEventListener("keyup", (e) => { this.keys.delete(e.code); this.fast = e.shiftKey; });
    window.addEventListener("blur", () => this.keys.clear());
  }
}
