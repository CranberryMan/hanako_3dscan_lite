// C++ ↔ UI 메시지 브리지 (Bridge.h의 형식과 짝을 이룸)
//   요청: Scan360.call("app.getInfo", {...}) → Promise<result>
//   이벤트: Scan360.on("log", data => ...)
(() => {
  const host = window.chrome && window.chrome.webview;
  const pending = new Map();
  const listeners = new Map();
  let nextId = 1;

  if (host) {
    host.addEventListener("message", (ev) => {
      const msg = ev.data;
      if (!msg || typeof msg !== "object") return;
      if (msg.type === "reply") {
        const p = pending.get(msg.id);
        if (!p) return;
        pending.delete(msg.id);
        msg.ok ? p.resolve(msg.result) : p.reject(new Error(msg.error || "알 수 없는 오류"));
      } else if (msg.type === "event") {
        for (const fn of listeners.get(msg.name) || []) {
          try { fn(msg.data); } catch (e) { console.error(e); }
        }
      }
    });
  }

  window.Scan360 = {
    available: !!host,
    call(type, payload = {}) {
      if (!host) return Promise.reject(new Error("WebView2 호스트 밖에서 실행 중"));
      const id = nextId++;
      return new Promise((resolve, reject) => {
        pending.set(id, { resolve, reject });
        host.postMessage({ id, type, payload });
      });
    },
    on(name, fn) {
      if (!listeners.has(name)) listeners.set(name, []);
      listeners.get(name).push(fn);
    },
  };
})();
