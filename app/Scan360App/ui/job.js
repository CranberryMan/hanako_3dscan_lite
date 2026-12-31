// 오래 걸리는 작업의 공통 UI: 실행·취소 버튼, 진행 막대, 메시지
// C++: Bridge::StartJob — 이벤트 job.progress / job.done / job.failed / job.cancelled

const $ = (id) => document.getElementById(id);

// stages: { stageName: [시작 비율, 폭, 표시 이름] } — 전체 막대에서 각 단계가 차지하는 구간
// run: 실행 버튼의 id들. lock: 작업이 도는 동안 함께 끌 버튼. runCall: (버튼 id) => Promise. 결과가 false면 시작 안 한 것으로 본다.
export function bindJob({ job, run, lock = [], cancel, progress, bar, msg, stages, runCall, onDone, onStop }) {
  let running = false;
  let hasProject = false;

  const update = () => {
    for (const id of [...run, ...lock]) $(id).disabled = running || !hasProject || !!$(id).dataset.noSource;
    $(cancel).hidden = $(cancel).disabled = !running;
  };
  let all = 0;  // 이 작업의 진행률 (0~1)
  const setRunning = (on) => {
    running = on;
    if (on) { all = 0; $(progress).hidden = false; }
    update();
  };
  const show = ({ stage, fraction, message }) => {
    const [base, span, label] = stages[stage] || [all, 0, ""];  // 이름표가 없는 단계는 막대를 그대로 두고 글만 보여 준다
    all = base + span * fraction;
    $(bar).style.width = `${(all * 100).toFixed(1)}%`;
    $(msg).textContent = message.startsWith(label) ? message : `${label} · ${message}`;
  };

  for (const id of run) {
    $(id).onclick = async () => {
      try {
        setRunning(true);
        $(bar).style.width = "0%";
        $(msg).textContent = "시작";
        if (await runCall(id) === false) { setRunning(false); $(progress).hidden = $(msg).textContent === "시작"; }  // 까닭을 적어 두었으면 보인다
      } catch (e) {
        setRunning(false);
        $(msg).textContent = e.message;
      }
    };
  }
  $(cancel).onclick = () => {
    $(cancel).disabled = true;
    $(msg).textContent = "취소 중…";
    Scan360.call("job.cancel").catch(() => {});
  };

  if (Scan360.available) {
    Scan360.on("job.progress", (d) => {
      if (d.job !== job) return;
      if (!running) setRunning(true);  // 새 프로젝트를 만들면 사진 넣기가 저절로 시작된다
      show(d);
    });
    Scan360.on("job.done", (d) => {
      if (d.job !== job) return;
      setRunning(false);
      $(bar).style.width = "100%";
      onDone(d.result);
    });
    const stopped = (d, text) => { if (d.job === job) { setRunning(false); $(msg).textContent = text; onStop?.(); } };
    Scan360.on("job.failed", (d) => stopped(d, `실패: ${d.error}`));
    Scan360.on("job.cancelled", (d) => stopped(d, "취소됨"));
    // 페이지를 다시 열었을 때 작업이 돌고 있으면 버튼 상태를 맞춘다
    Scan360.call("job.status").then((s) => {
      setRunning(s.running && s.job === job);
      if (running && s.progress?.job === job) show(s.progress);
    }).catch(() => {});
  }

  return {
    refresh: update,
    setProject(p) { hasProject = !!p; update(); },
    message(text) { $(msg).textContent = text; },
  };
}
