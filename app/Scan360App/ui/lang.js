// 화면 글을 일본어로 보여 준다. 소스에는 한국어만 있고, 글이 화면에 나타나는 순간 사전(ja.js)에서 찾아 바꾼다.
// 원래 글을 적어 두었다가 한국어로 되돌릴 때 다시 넣으므로, 하던 일을 잃지 않고 언제든 바꿀 수 있다.
//   Scan360Lang.current  "ko" | "ja"
//   Scan360Lang.set("ja")
(() => {
  const HANGUL = /[가-힣]/;
  const count = (s) => (s.match(/[가-힣]/g) || []).length;
  const tidy = (s) => s.replace(/\s+/g, " ").trim();

  // ---------- 사전 ----------
  // 값이 들어가는 글은 정규식으로 만든다. 뒤에 세는 말이 오는 자리에는 "100만" 말고는 한글로 끝나는 값이 올 수 없다 ("천장"은 "{0}장"이 아니다)
  const COUNTER = /^(개|장|초|분|시간|곳|군데|만|배|면|번|단계|프레임|쌍|픽셀|가지|월|일)/;
  const whole = new Map(), forms = [];
  // 이어 붙이는 글은 앞뒤에 이음표가 있다 ("· 묶음", "{0} · 쌍 {1}개", ". 이대로 진행하면 …"). 뗀 것도 함께 넣어 어디에서 끊어도 찾게 한다
  const bare = (s) => s.replace(/^(\{\d+\}\s*)?[·,、+→]\s*|^\. |^。/, "").replace(/\s*[·,、+→]$/, "");
  const holes = (s) => (s.match(/\{\d+\}/g) || []).sort().join();
  const given = Object.entries(window.SCAN360_JA);
  const cut = given.map((pair) => pair.map(bare)).filter(([ko, ja]) => ko && !(ko in window.SCAN360_JA) && holes(ko) === holes(ja));
  for (const [ko, ja] of [...given, ...cut]) {
    const parts = ko.split(/\{(\d+)\}/);  // 글, 번호, 글, 번호, …, 글
    if (parts.length === 1) { whole.set(ko, ja); continue; }
    const fixed = parts.filter((_, i) => i % 2 === 0);
    if (!fixed.some((s) => s.trim())) continue;  // 이음표를 떼니 값만 남은 것
    const source = parts.map((p, i) => (i % 2 === 0 ? p.replace(/[\\^$.*+?()[\]{}|]/g, "\\$&")
      : COUNTER.test(parts[i + 1]) ? "((?:.*?(?:[^가-힣]|\\d만))?)" : "(.*?)")).join("").replace(/ ((?:\(\.\*\?\))+)$/, "(?: |$)$1");  // 끝의 값이 비면 그 앞의 빈칸도 없다
    forms.push({
      ja, test: new RegExp(`^${source}$`), order: parts.filter((_, i) => i % 2),
      key: fixed.reduce((a, b) => (b.length > a.length ? b : a)).trim(), size: fixed.join("").length,
    });
  }
  forms.sort((a, b) => b.size - a.size);  // 정해진 글이 긴 것부터 맞춰 본다
  const words = [...whole].filter(([ko]) => ko.length > 1).sort((a, b) => b[0].length - a[0].length);

  // ---------- 한 줄 바꾸기 ----------
  const remember = (work) => {
    const memo = new Map();
    return (text) => {
      let result = memo.get(text);
      if (result === undefined) {
        if (memo.size > 5000) memo.clear();
        memo.set(text, result = work(text));
      }
      return result;
    };
  };
  const assembled = remember(assemble);
  const known = (text) => {
    if (!HANGUL.test(text)) return [text, 0, 0];
    const [, before, body, after] = /^(\s*)([\s\S]*?)(\s*)$/.exec(text);  // 문장에 넣는 값에는 빈칸이 붙어 있기도 하다 (" (6번 뺌)")
    const [ja, left, parts] = assembled(body);
    return [before + ja + after, left, parts];
  };
  // 사전의 글로 맞춰 보고도 남으면 아는 낱말만 바꾼다. 다른 글자에 붙어 있으면 다른 말일 수 있으니 그대로 둔다
  const translate = remember((text) => {
    let [ja, left] = known(text);
    if (left) for (const [ko, to] of words)
      if (ja.includes(ko)) ja = ja.replace(new RegExp(`(?<![가-힣])${ko.replace(/[\\^$.*+?()[\]{}|]/g, "\\$&")}(?![가-힣])`, "g"), () => to);
    return ja;
  });

  // 사전에 있는 글과 그것을 이어 붙인 것: [일본어, 남은 한국어 글자 수, 조각 수]
  // 한국어가 덜 남는 쪽을, 같으면 덜 쪼갠 쪽을 고른다. 낱말만 이은 문장이 사전에 통째로 있는 번역보다 앞서지 않게 한다
  function assemble(text) {
    if (whole.has(text)) return [whole.get(text), 0, 1];
    const log = /^((?:[\d:.]+ )?\[(?:DEBUG|INFO|WARN|ERROR)\] )(.+)$/.exec(text);  // 작업 기록의 시각과 "[WARN]"을 떼어야 사전의 "[텍스처] …"를 찾는다
    if (log) {
      const [ja, left, parts] = known(log[2]);
      return [log[1] + ja, left, parts];
    }
    let best = [text, count(text), 0];
    const offer = (pieces, join, parts = 0) => {
      const done = pieces.map(known);
      const ja = join(...done.map((d) => d[0])), left = count(ja);
      for (const d of done) parts += d[2];
      if (left < best[1] || (left === best[1] && parts < best[2])) best = [ja, left, parts];
    };
    const cutAt = (at, cut, keep) => {
      if (at > 0) offer([text.slice(0, at + keep), cut === " (" ? text.slice(at + 1) : text.slice(at + cut.length)],
        (a, b) => a + (cut === ", " ? "、" : keep && a.endsWith("。") ? "" : cut === " (" ? " " : cut.slice(keep)) + b);
    };
    for (let at = text.indexOf(" · "); at >= 0; at = text.indexOf(" · ", at + 1)) cutAt(at, " · ", 0);
    for (const f of forms) {
      const m = text.includes(f.key) && f.test.exec(text);
      if (m) offer(m.slice(1), (...values) => f.ja.replace(/\{(\d+)\}/g, (_, n) => values[f.order.indexOf(n)]), 1);
      if (!best[1] && best[2] === 1) return best;
    }
    const tool = /^(\[[^\]]+\]) (.+)$/.exec(text);  // 도구의 출력에 이름표를 붙인 것 ("[AI 힌트] 모델 올림 · GPU 3.1 GB")
    if (tool) offer([tool[1], tool[2]], (a, b) => `${a} ${b}`);
    // 문장 끝의 마침표만 뗀 것. 사전의 글이 괄호로 끝날 수 있어서 ("… (한자리에 겹침).") 아래처럼 한꺼번에 떼면 찾지 못한다
    if (/[^.]\.$/.test(text)) offer([text.slice(0, -1)], (ja) => ja.replace(/。$/, "") + "。");
    // 앞뒤의 숫자와 기호를 뗀 것. 사전에 기호까지 함께 있으면 그쪽이 낫다
    const [, head, body, tail] = /^([^가-힣]*)(.*?)([^가-힣]*)$/.exec(text);
    if (head || tail) offer([body], (ja) => head + ja + tail, 1);
    // 문장, 쌍점, 괄호. 둘째 값이 1이면 부호를 앞 글에 붙여 둔다. 쌍점은 사전에 "요청 실패:"처럼 붙은 것과 뗀 것이 모두 있다
    for (const [cut, keep] of [[". ", 1], ["? ", 1], [": ", 1], [": ", 0], [", ", 0], [" → ", 0], [" + ", 0], [" / ", 0], [" (", 0]])
      for (const at of new Set([text.indexOf(cut), text.lastIndexOf(cut)])) cutAt(at, cut, keep);
    return best;
  }

  // 여러 줄이면 통째로 찾아보고, 없으면 줄마다 따로 바꾼다
  function translateAll(text) {
    const one = translate(tidy(text));
    return HANGUL.test(one) && text.includes("\n") ? text.split("\n").map((line) => translate(tidy(line))).join("\n") : one;
  }

  // ---------- 화면 ----------
  const ATTRIBUTES = ["title", "placeholder", "aria-label", "alt"];
  const texts = new WeakMap(), marks = new WeakMap();  // 바꾼 글의 원래 글
  const fixedText = (el) => !el || el.closest('script, style, textarea, [translate="no"]');

  function showText(node) {
    const ko = node.data;
    if (!HANGUL.test(ko) || fixedText(node.parentElement)) return;
    const [, before, body, after] = /^(\s*)([\s\S]*?)(\s*)$/.exec(ko);
    const ja = before + translateAll(body) + after;
    if (ja === ko) return;
    node.data = ja;
    texts.set(node, { ko, ja });
  }

  function showAttribute(el, name) {
    const ko = el.getAttribute(name);
    if (!ko || !HANGUL.test(ko) || fixedText(el)) return;
    const ja = translateAll(ko);
    if (ja === ko) return;
    el.setAttribute(name, ja);
    marks.set(el, { ...marks.get(el), [name]: { ko, ja } });
  }

  function each(root, onText, onAttribute) {
    if (root.nodeType === Node.TEXT_NODE) return onText(root);
    if (root.nodeType !== Node.ELEMENT_NODE) return;
    const walk = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT);
    for (let node = root; node; node = walk.nextNode()) {
      if (node.nodeType === Node.TEXT_NODE) onText(node);
      else for (const name of ATTRIBUTES) if (node.hasAttribute(name)) onAttribute(node, name);
    }
  }

  const observer = new MutationObserver((changes) => {
    for (const c of changes) {
      if (c.type === "characterData") showText(c.target);
      else if (c.type === "attributes") showAttribute(c.target, c.attributeName);
      else for (const node of c.addedNodes) each(node, showText, showAttribute);
    }
    observer.takeRecords();  // 방금 내가 바꾼 것
  });

  // ---------- 바꾸기 ----------
  const lang = { current: "ko", set, translate: translateAll };
  function set(next) {
    if (next === lang.current) return;
    lang.current = document.documentElement.lang = next;
    if (next === "ja") {
      observer.observe(document, { subtree: true, childList: true, characterData: true, attributes: true, attributeFilter: ATTRIBUTES });
      each(document.documentElement, showText, showAttribute);
      observer.takeRecords();
    } else {
      observer.disconnect();
      each(document.documentElement,
        (node) => { const t = texts.get(node); if (t?.ja === node.data) node.data = t.ko; },
        (el, name) => { const t = marks.get(el)?.[name]; if (t?.ja === el.getAttribute(name)) el.setAttribute(name, t.ko); });
    }
    history.replaceState(null, "", `?lang=${next}`);  // 화면을 새로 고쳐도 그대로
  }

  window.Scan360Lang = lang;
  if (new URLSearchParams(location.search).get("lang") === "ja") set("ja");
})();
