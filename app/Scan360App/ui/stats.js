// 결과 숫자 칸: 이름과 값 한 쌍, 시간과 개수 적기

export function stat(k, v, cls) {
  const d = document.createElement("div");
  if (cls) d.className = cls;
  const dt = document.createElement("dt"); dt.textContent = k;
  const dd = document.createElement("dd"); dd.textContent = v;
  d.append(dt, dd);
  return d;
}

export const fmtTime = (seconds) => {  // 먼저 반올림한다. 나눈 뒤에 하면 "1분 60초"가 나온다
  const s = Math.round(seconds), m = Math.round(s / 60);
  return s >= 3600 ? `${Math.floor(m / 60)}시간 ${m % 60}분` : s >= 60 ? `${Math.floor(s / 60)}분 ${s % 60}초` : `${s}초`;
};
export const fmtCount = (n) => (n >= 1e6 ? `${Math.round(n / 1e4).toLocaleString()}만` : n >= 1e4 ? `${(n / 1e4).toFixed(1)}만` : n.toLocaleString());
