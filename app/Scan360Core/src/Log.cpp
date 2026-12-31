#include "scan360/Log.h"

#include "scan360/StringUtil.h"

#include <windows.h>

#include <chrono>
#include <format>
#include <fstream>
#include <mutex>

namespace scan360 {

namespace {

constexpr uintmax_t kMaxFile = 20 << 20;

struct LogState {
    std::mutex mutex;
    std::ofstream file;
    Log::Sink sink;
};

LogState& State() {
    static LogState state;
    return state;
}

}  // namespace

const char* ToString(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO";
        case LogLevel::Warn: return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "?";
}

void Log::SetFile(const std::filesystem::path& path) {
    auto& s = State();
    std::scoped_lock lock(s.mutex);
    if (s.file.is_open()) s.file.close();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (const auto size = std::filesystem::file_size(path, ec); !ec && size > kMaxFile) {
        // 앱을 둘 켜서 다른 쪽이 쓰고 있으면 옮기지 못한다. 그때는 그대로 이어 쓴다
        auto old = path;
        std::filesystem::rename(path, old.replace_extension(L".old.log"), ec);
    }
    s.file.open(path, std::ios::app | std::ios::binary);
}

void Log::SetSink(Sink sink) {
    auto& s = State();
    std::scoped_lock lock(s.mutex);
    s.sink = std::move(sink);
}

void Log::Write(LogLevel level, std::string_view utf8Message) {
    const auto now = std::chrono::zoned_time{std::chrono::current_zone(),
                                             std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now())};
    const std::string line = std::format("{:%H:%M:%S} [{}] {}", now, ToString(level), utf8Message);

    Sink sinkCopy;
    {
        auto& s = State();
        std::scoped_lock lock(s.mutex);
        OutputDebugStringW((Utf8ToWide(line) + L"\n").c_str());
        if (s.file.is_open()) {
            s.file << std::format("{:%F} ", now) << line << '\n';
            s.file.flush();
        }
        sinkCopy = s.sink;
    }
    if (sinkCopy) sinkCopy(level, line);
}

}  // namespace scan360
