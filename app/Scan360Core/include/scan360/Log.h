#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace scan360 {

enum class LogLevel { Debug, Info, Warn, Error };

// 간단한 스레드 안전 로거.
// - 디버거 출력(OutputDebugString)으로 항상 내보낸다
// - 파일 경로를 지정하면 파일에도 날짜와 함께 덧붙인다. 20MB를 넘으면 다음에 열 때 <이름>.old.log로 옮기고 새로 시작한다
// - 싱크(sink)를 등록하면 UI로도 전달한다 (예: WebView로 로그 스트리밍)
class Log {
public:
    using Sink = std::function<void(LogLevel, const std::string& utf8Line)>;

    static void SetFile(const std::filesystem::path& path);
    static void SetSink(Sink sink);
    static void Write(LogLevel level, std::string_view utf8Message);

    static void Debug(std::string_view m) { Write(LogLevel::Debug, m); }
    static void Info(std::string_view m) { Write(LogLevel::Info, m); }
    static void Warn(std::string_view m) { Write(LogLevel::Warn, m); }
    static void Error(std::string_view m) { Write(LogLevel::Error, m); }
};

const char* ToString(LogLevel level);

}  // namespace scan360
