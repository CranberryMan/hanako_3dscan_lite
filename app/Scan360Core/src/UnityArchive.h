#pragma once
// .unitypackage를 Unity 없이 쓴다. gzip으로 묶은 tar이고, 파일마다 GUID 이름의 폴더에 asset(내용), asset.meta(GUID), pathname(놓을 자리)이 든다.
// Scan360Core 내부 전용 헤더.

#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

namespace scan360 {

class UnityArchive {
    gzFile file_;
    size_t padding_ = 0;  // tar는 512바이트씩 센다
    const std::time_t time_ = std::time(nullptr);

    void Put(const void* data, size_t size) {
        for (auto* p = static_cast<const char*>(data); size > 0;) {
            const auto n = static_cast<unsigned>(std::min<size_t>(size, 1u << 30));
            if (gzwrite(file_, p, n) != static_cast<int>(n)) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요.");
            p += n, size -= n;
        }
    }
    void Pad() {
        const char zero[512]{};
        Put(zero, padding_);
        padding_ = 0;
    }
    void Entry(const std::string& name, uint64_t size) {
        Pad();
        char h[512]{};
        name.copy(h, 99);
        std::snprintf(h + 100, 8, "%07o", 0644);
        std::snprintf(h + 108, 8, "%07o", 0);
        std::snprintf(h + 116, 8, "%07o", 0);
        std::snprintf(h + 124, 12, "%011llo", static_cast<unsigned long long>(size));
        std::snprintf(h + 136, 12, "%011llo", static_cast<unsigned long long>(time_));  // Unity가 이 시각으로 파일이 바뀌었는지 본다
        std::memset(h + 148, ' ', 8);
        h[156] = '0';
        std::memcpy(h + 257, "ustar\0" "00", 8);
        unsigned sum = 0;
        for (const char c : h) sum += static_cast<unsigned char>(c);
        std::snprintf(h + 148, 7, "%06o", sum);
        Put(h, sizeof(h));
        padding_ = static_cast<size_t>((512 - size % 512) % 512);
    }

public:
    // 같은 자리의 파일은 늘 같은 GUID. 다시 내보낸 패키지를 가져오면 앞의 것이 새것으로 바뀐다
    static std::string Guid(const std::string& path) {
        uint64_t a = 0xcbf29ce484222325, b = 0x84222325cbf29ce4;
        for (const char c : path) a = (a ^ static_cast<unsigned char>(c)) * 0x100000001b3, b = (b ^ static_cast<unsigned char>(c)) * 0x9fb21c651e98df25;
        return std::format("{:016x}{:016x}", a, b);
    }

    // 압축은 가장 빠른 단계로 한다. 거의 다 차지하는 PNG는 더 오래 눌러도 줄지 않는다
    explicit UnityArchive(const std::filesystem::path& file) : file_(gzopen_w(file.c_str(), "wb1")) {
        if (!file_) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요.");
        gzbuffer(file_, 1 << 20);
    }
    ~UnityArchive() {
        if (file_) gzclose(file_);
    }
    UnityArchive(const UnityArchive&) = delete;
    UnityArchive& operator=(const UnityArchive&) = delete;

    // path = 프로젝트 안의 자리 (Assets/…). 이어서 Write로 정확히 size바이트를 쓴다. meta가 비면 Unity가 기본 설정으로 읽는다
    void Begin(const std::string& path, uint64_t size, std::string meta = {}) {
        if (meta.empty()) meta = "fileFormatVersion: 2\nguid: " + Guid(path) + "\n";
        const std::string folder = meta.substr(meta.find("guid: ") + 6, 32);
        for (const auto& [name, text] : {std::pair<const char*, const std::string&>{"/pathname", path}, {"/asset.meta", meta}}) {
            Entry(folder + name, text.size());
            Put(text.data(), text.size());
        }
        Entry(folder + "/asset", size);
    }
    void Write(const void* data, size_t size) { Put(data, size); }
    void Add(const std::string& path, std::string_view content, const std::string& meta = {}) {
        Begin(path, content.size(), meta);
        Put(content.data(), content.size());
    }
    void Close() {
        Pad();
        const char end[1024]{};  // tar는 빈 두 칸으로 끝난다
        Put(end, sizeof(end));
        const int code = gzclose(file_);
        file_ = nullptr;
        if (code != Z_OK) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요.");
    }
};

}  // namespace scan360
