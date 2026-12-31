#pragma once
// COLMAP을 라이브러리로 돌릴 때 쓰는 공용 도구 (ObjectAlign.cpp, ObjectRefine.cpp, Texture.cpp). Scan360Core 내부 전용 헤더.
//  - glog → 앱 로그
//  - 막히는 함수를 진행률 보고·취소 확인과 함께 돌리기

#include "scan360/Progress.h"

#include <glog/logging.h>

#include <functional>
#include <string>

namespace scan360::colmap_util {

// COLMAP이 glog로 찍는 줄을 앱 로그로 보낸다. 사진마다 찍는 줄("Registering image #3 (4)" 등)은 파일에만 남는다
class ColmapLogSink : public google::LogSink {
public:
    void send(google::LogSeverity severity, const char* full, const char* base, int line,
              const google::LogMessageTime& time, const char* message, size_t length) override;
};

// glog 초기화 (한 번만). COLMAP의 CHECK 실패(FATAL) 이유가 앱 로그에 남도록 FATAL 싱크도 붙인다.
void InitGlogOnce();

class SinkScope {
public:
    explicit SinkScope(ColmapLogSink& s);
    ~SinkScope();
    SinkScope(const SinkScope&) = delete;
    SinkScope& operator=(const SinkScope&) = delete;

private:
    ColmapLogSink& sink_;
};

// 예: 75초 → "1분 15초"
std::string FormatSeconds(double seconds);

struct Status {
    double fraction = 0.5;
    std::string message;
};

// 막히는 작업(표면 잇기, 메시 줄이기 등)을 다른 스레드에서 돌리며 진행 상황을 보고한다.
// status()가 있으면 (진행률, 메시지)를 받아 보고하고, 없으면 what과 경과 시간을 보고한다.
// 취소는 작업이 스스로 멈춘 뒤(또는 끝난 뒤)에 CancelledError로 반영된다.
void RunBlocking(const std::function<void()>& work, Progress& progress, const std::string& stage,
                 const std::string& what, const std::function<Status()>& status = {});

}  // namespace scan360::colmap_util
