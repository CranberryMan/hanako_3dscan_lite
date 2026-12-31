#include "ColmapUtil.h"

#include "scan360/Log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <format>
#include <mutex>
#include <thread>

namespace scan360::colmap_util {

void ColmapLogSink::send(google::LogSeverity severity, const char* /*full*/, const char* /*base*/, int /*line*/,
                         const google::LogMessageTime& /*time*/, const char* message, size_t length) {
    const std::string m(message, length);
    if (m.empty() || m.find_first_not_of(" =-") == std::string::npos) return;  // 구분선
    if (severity >= google::GLOG_FATAL) return;                                // FatalSink가 항상 남긴다
    if (severity >= google::GLOG_ERROR) Log::Error("[COLMAP] " + m);
    else Log::Debug("[COLMAP] " + m);  // 주의(WARNING)도 안쪽 이야기다. 화면의 '주의' 수에 넣지 않고 파일에만 남긴다
}

namespace {
// COLMAP의 CHECK 실패(glog FATAL)는 예외가 아니라 프로그램 강제 종료다. 단계가 끝나 진행용 싱크를 뗀 뒤에도
// 그 이유가 앱 로그에 남도록 FATAL만 받는 싱크를 항상 붙여 둔다.
class FatalSink : public google::LogSink {
public:
    void send(google::LogSeverity severity, const char* /*full*/, const char* base, int line,
              const google::LogMessageTime& /*time*/, const char* message, size_t length) override {
        if (severity < google::GLOG_FATAL) return;
        Log::Error(std::format("[COLMAP 치명적 오류] {}:{} {}", base ? base : "?", line, std::string(message, length)));
    }
};
}  // namespace

void InitGlogOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        FLAGS_logtostderr = true;  // glog가 %TEMP%에 로그 파일을 만들지 않게
        FLAGS_minloglevel = google::GLOG_INFO;
        if (!google::IsGoogleLoggingInitialized()) google::InitGoogleLogging("HanakoLite");
        static FatalSink fatal;
        google::AddLogSink(&fatal);
        google::InstallFailureFunction([] {
            Log::Error("COLMAP 내부 오류로 계산을 멈춥니다 (바로 앞의 [COLMAP 치명적 오류] 참고)");
            std::abort();
        });
    });
}

SinkScope::SinkScope(ColmapLogSink& s) : sink_(s) { google::AddLogSink(&sink_); }
SinkScope::~SinkScope() { google::RemoveLogSink(&sink_); }

std::string FormatSeconds(double s) {
    const int t = static_cast<int>(s);
    return t >= 3600 ? std::format("{}시간 {}분", t / 3600, t % 3600 / 60)
         : t >= 60   ? std::format("{}분 {}초", t / 60, t % 60)
                     : std::format("{}초", t);
}

void RunBlocking(const std::function<void()>& work, Progress& progress, const std::string& stage,
                 const std::string& what, const std::function<Status()>& status) {
    std::exception_ptr error;
    std::atomic<bool> done{false};
    std::thread t([&] {
        try {
            work();
        } catch (...) {
            error = std::current_exception();
        }
        done = true;
    });
    const auto t0 = std::chrono::steady_clock::now();
    while (!done) {
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        Status st = status ? status() : Status{0.5, what};
        st.fraction = std::clamp(st.fraction, 0.0, 1.0);
        // status가 있으면 메시지를 그대로 (경과 시간은 호출한 쪽이 필요하면 넣는다)
        std::string msg = status ? st.message : std::format("{} · {}", what, FormatSeconds(s));
        if (progress.Cancelled()) msg += " · 취소하는 중 (지금 처리 중인 부분이 끝나면 멈춥니다)";
        progress.Report(stage, st.fraction, msg);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    t.join();
    if (error) std::rethrow_exception(error);
    progress.ThrowIfCancelled();
}

}  // namespace scan360::colmap_util
