#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>

namespace scan360 {

// 작업 취소 시 던진다. 작업 실행부가 잡아서 "취소됨"으로 처리한다.
struct CancelledError : std::runtime_error {
    CancelledError() : std::runtime_error("취소됨") {}
};

// 긴 작업의 진행률 보고와 취소 확인.
// report는 작업 스레드에서 불린다. 너무 자주 부르지 않도록 Report()가 0.1초 간격으로 거른다.
class Progress {
public:
    using Callback = std::function<void(const std::string& stage, double fraction, const std::string& message)>;

    Progress(Callback cb, const std::atomic<bool>* cancel) : cb_(std::move(cb)), cancel_(cancel) {}

    void Report(const std::string& stage, double fraction, const std::string& message = {}, bool force = false) {
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - last_ < std::chrono::milliseconds(100)) return;
        last_ = now;
        if (cb_) cb_(stage, fraction, message);
    }
    Progress Silent() const { return Progress({}, cancel_); }
    // 같은 취소 신호를 쓰되 보고는 cb로 (작업 안에서 다른 단계를 통째로 돌릴 때)
    Progress Wrap(Callback cb) const { return Progress(std::move(cb), cancel_); }
    bool Cancelled() const { return cancel_ && cancel_->load(); }
    void ThrowIfCancelled() const {
        if (Cancelled()) throw CancelledError();
    }

private:
    Callback cb_;
    const std::atomic<bool>* cancel_;
    std::chrono::steady_clock::time_point last_{};
};

}  // namespace scan360
