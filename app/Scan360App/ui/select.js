// 다듬기(trim.js)에서 고른 곳을 다루는 줄: [더하기] [빼기] · 뒤쪽까지 · 고른 면의 수 · [고른 곳 지우기] [고르기 풀기].
// 올가미와 고르기 붓은 색만 칠하고, 지우는 것은 [고른 곳 지우기]다. Shift를 누른 채 그리면 언제나 뺀다 (pointcloud.js)

export const PLUS = [0.2, 0.55, 1], MINUS = [1, 0.6, 0.18];  // 붓의 색: 더하기, 빼기
// 골라 놓고 지우지 않은 채 저장하려 할 때
export const PENDING = "파랗게 고른 곳이 남아 있습니다. [고른 곳 지우기]나 [고르기 풀기]를 먼저 누르세요.";

// host: 비어 있는 줄. erase(), clear(): 누른 단추. changed(): 더하기·빼기를 바꿨다
export function selectRow(host, { erase, clear, changed }) {
  const make = (tag, text, title) => Object.assign(document.createElement(tag), { textContent: text, title: title ?? "" });
  const button = (text, title, run) => Object.assign(make("button", text, title), { className: "small", onclick: run });
  let minus = false, count = 0;

  const modes = Object.assign(make("span"), { className: "seg" });
  const plusButton = button("더하기", "그린 곳을 더 고릅니다", () => setMinus(false));
  const minusButton = button("빼기", "그린 곳을 고른 것에서 뺍니다 (Shift를 누른 채 그려도 됩니다)", () => setMinus(true));
  modes.append(plusButton, minusButton);
  const deepLabel = Object.assign(make("label", "", "가려져서 안 보이는 뒤쪽까지 함께 고릅니다"), { className: "toggle" });
  const deep = Object.assign(make("input"), { type: "checkbox" });
  deepLabel.append(deep, " 뒤쪽까지");
  const number = Object.assign(make("span"), { className: "muted mono" });
  const actions = [button("고른 곳 지우기", "파랗게 칠한 곳을 지웁니다 (Delete 키)", erase), button("고르기 풀기", "지우지 않고 칠한 색만 거둡니다 (Esc 키)", clear)];
  host.replaceChildren(modes, deepLabel, number, ...actions);

  function setMinus(on) {
    minus = on;
    plusButton.classList.toggle("active", !on);
    minusButton.classList.toggle("active", on);
    changed();
  }
  function show(n) {
    count = n;
    number.textContent = n ? `고른 면 ${n.toLocaleString()}개` : "";
    for (const b of actions) b.disabled = !n;
  }
  setMinus(false);
  show(0);

  return {
    minus: () => minus,
    deep: () => deep.checked,
    color: (less = minus) => (less ? MINUS : PLUS),
    show,
    pending: () => count > 0,
    // 이 줄이 쓸 키면 그 일을 하고 참을 돌려준다
    key(e) {
      if (!count || e.ctrlKey || e.altKey || e.metaKey || (e.key !== "Escape" && e.key !== "Delete")) return false;
      e.preventDefault();
      if (e.key === "Delete") erase(); else clear();
      return true;
    },
  };
}
