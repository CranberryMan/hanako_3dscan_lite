#pragma once
// 결과를 안전하게 쓰는 도구. Scan360Core 내부 전용 헤더.

#include <io.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>

namespace scan360::history {
namespace fs = std::filesystem;

// 아직 없는 이름: <base>_<지금 시각>. 이름만 바꿔 옮길 수 있게 같은 드라이브에 둔다
inline fs::path Unique(const fs::path& base) {
    auto suffix = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    fs::path dest;
    do { dest = base.wstring() + L"_" + std::to_wstring(suffix++); } while (fs::exists(dest));
    return dest;
}

// 다른 이름으로 다 쓴 뒤에 바꾸므로 도중에 꺼져도 앞의 것이 남는다
inline void Save(const fs::path& path, const std::string& content) {
    const auto temp = Unique(path.wstring() + L".tmp");
    std::error_code ec;
    FILE* out = nullptr;
    bool ok = !_wfopen_s(&out, temp.c_str(), L"wb") && fwrite(content.data(), 1, content.size(), out) == content.size() && !fflush(out) &&
              !_commit(_fileno(out));  // 디스크에 닿기 전에 이름을 바꾸면 전원이 나갔을 때 빈 파일이 남는다
    if (out) ok = !fclose(out) && ok;
    if (!ok) {
        fs::remove(temp, ec);
        throw std::runtime_error("결과 파일을 저장할 수 없습니다. 디스크 공간을 확인하세요.");
    }
    // 화면이나 다른 프로그램이 읽는 동안에는 바꿀 수 없다. 기다리는 시간을 늘려 간다: 늘 같으면 같은 박자로 읽는 프로그램과 매번 부딪힌다
    for (int i = 1; i <= 20; ++i) {
        fs::rename(temp, path, ec);
        if (!ec) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10 * i));
    }
    const std::error_code why = ec;
    fs::remove(temp, ec);
    throw fs::filesystem_error("rename", path, why);
}

// 쓰고 난 폴더를 지운다. 막 끝난 프로그램이 파일을 조금 더 쥐고 있을 때가 있어 몇 초 동안 다시 해 본다
inline bool Discard(const fs::path& dir) noexcept {
    std::error_code ec;
    for (int i = 0; i < 25; ++i) {
        fs::remove_all(dir, ec);
        if (!fs::exists(dir, ec)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return false;
}

}  // namespace scan360::history
