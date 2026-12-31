#include "Trouble.h"

#include "Names.h"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <format>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string_view>

#include "scan360/GpuMemory.h"
#include "scan360/StringUtil.h"
#include "scan360/Version.h"

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace scan360::app::Trouble {
namespace {

std::string Utf8(const fs::path& p) { return WideToUtf8(p.wstring()); }
bool Letter(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }
bool In(std::string_view set, char c) { return set.find(c) != std::string_view::npos; }

// ---------- 갑자기 꺼질 때 ----------
wchar_t g_log[1024];
fs::path g_running;
bool g_crashed = false;

void Append(const char* text, int size) {
    const HANDLE file = CreateFileW(g_log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD n = 0;
    WriteFile(file, text, static_cast<DWORD>(size), &n, nullptr);
    CloseHandle(file);
}

// 부르던 함수들을 "파일+자리"로 적는다. 함수 이름은 그 판의 지도 파일(docs/releases의 -map.zip)에서 찾는다
int WalkStack(CONTEXT context, char* out, int room) {
    int size = 0;
    __try {
        for (int i = 0; i < 40 && size < room - 300; ++i) {
            HMODULE module = nullptr;
            wchar_t path[512]{};
            if (context.Rip && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                                  reinterpret_cast<LPCWSTR>(context.Rip), &module))
                GetModuleFileNameW(module, path, 511);
            const wchar_t* name = wcsrchr(path, L'\\');
            size += std::snprintf(out + size, room - size, "    %ls+0x%llX\n", name ? name + 1 : L"?", context.Rip - reinterpret_cast<DWORD64>(module));
            DWORD64 base = 0, frame = 0;
            void* data = nullptr;
            if (auto* entry = context.Rip ? RtlLookupFunctionEntry(context.Rip, &base, nullptr) : nullptr) {
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, entry, &context, &data, &frame, nullptr);
            } else {  // 스택을 쓰지 않는 함수이거나 없는 주소를 불렀다. 돌아갈 자리가 스택 맨 위에 있다
                context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
                context.Rsp += 8;
            }
            if (!context.Rip) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return size;
}

// 죽는 순간에는 메모리를 새로 잡거나 로그의 잠금을 기다릴 수 없다. 미리 잡아 둔 칸에 적어 파일에 바로 붙인다
void Record(const char* why, const CONTEXT& context) {
    static std::atomic_flag once;
    if (once.test_and_set()) return;
    static char text[16384];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int size = std::snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d.%03d [ERROR] 프로그램이 갑자기 꺼짐: %s\n", t.wYear, t.wMonth, t.wDay, t.wHour,
                             t.wMinute, t.wSecond, t.wMilliseconds, why);
    size += WalkStack(context, text + size, static_cast<int>(sizeof(text)) - size);
    Append(text, size);
}

LONG WINAPI OnCrash(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& r = *info->ExceptionRecord;
    char why[160];
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters > 1)
        std::snprintf(why, sizeof(why), "0x%08lX, 주소 0x%llX을(를) %s", r.ExceptionCode, static_cast<unsigned long long>(r.ExceptionInformation[1]),
                      r.ExceptionInformation[0] == 0 ? "읽다가" : r.ExceptionInformation[0] == 1 ? "쓰다가" : "부르다가");
    else
        std::snprintf(why, sizeof(why), "0x%08lX%s", r.ExceptionCode, r.ExceptionCode == 0xE06D7363 ? ", 아무도 받지 않은 C++ 오류" : "");
    Record(why, *info->ContextRecord);
    return EXCEPTION_CONTINUE_SEARCH;
}

void OnAbort(int) {
    CONTEXT context;
    RtlCaptureContext(&context);
    Record("스스로 멈춤 (abort)", context);
}

// ---------- 가리기 ----------
std::string Lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = c == '/' ? '\\' : static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return out;
}

// 대소문자와 빗금의 방향을 가리지 않는다. 폴더가 아닌 이름은 다른 낱말의 조각이면 두고 간다 ("test"가 이름이어도 "latest"는 그대로)
void Replace(std::string& text, const std::string& word, const std::string& to) {
    const std::string look = Lower(text), key = Lower(word);
    const bool path = key.find('\\') != std::string::npos;
    std::string out;
    size_t from = 0;
    for (size_t at = 0; (at = look.find(key, at)) != std::string::npos;) {
        const size_t end = at + key.size();
        if ((at && Letter(look[at - 1]) && Letter(key.front())) || (end < look.size() && Letter(look[end]) && Letter(key.back()) && !path)) {
            ++at;
            continue;
        }
        out.append(text, from, at - from).append(to);
        from = at = end;
    }
    if (from) text = out.append(text, from);
}

// "C:\폴더 이름\파일" 하나의 끝: 마지막 빗금 뒤의 빈칸이나 문장 부호 앞까지. 폴더 이름에는 빈칸이 있을 수 있다
size_t PathEnd(std::string_view line, size_t at) {
    size_t end = at;
    for (size_t i = at; i < line.size() && !In("\"<>|*?:", line[i]); ++i)
        if (line[i] == '\\' || line[i] == '/') end = i + 1;
    while (end < line.size() && !In(" \t\"'<>|*?:;,)]}", line[end])) ++end;
    return end;
}

void HidePaths(std::string& line) {
    for (size_t i = 0; i + 3 < line.size(); ++i) {
        const auto slash = [&](size_t k) { return line[k] == '\\' || line[k] == '/'; };
        const bool drive = std::isalpha(static_cast<unsigned char>(line[i])) && line[i + 1] == ':' && slash(i + 2);
        const bool share = line[i] == '\\' && line[i + 1] == '\\' && (Letter(line[i + 2]) || line[i + 2] < 0);
        if ((!drive && !share) || (i && (Letter(line[i - 1]) || line[i - 1] == '\\' || line[i - 1] == '>'))) continue;
        const size_t end = PathEnd(line, i + (drive ? 3 : 2));
        // 프로그램이 깔린 자리는 누구나 같고, 까닭을 찾는 데 쓴다
        const std::string rest = Lower(std::string_view(line).substr(i + 2, 15));
        if (drive && (rest.starts_with("\\program files") || rest.starts_with("\\windows\\"))) {
            i = end - 1;
            continue;
        }
        line.replace(i, end - i, "<경로>");
        i += std::string_view("<경로>").size() - 1;
    }
}

// 사진의 이름. 앱이 스스로 지은 것(0001.jpg)은 둔다
void HideMedia(std::string& line) {
    static const char* const kinds[] = {"jpg", "jpeg", "heic", "heif", "png", "webp", "dng", "tif", "tiff"};
    for (size_t dot = 0; (dot = line.find('.', dot)) != std::string::npos; ++dot) {
        size_t end = dot + 1;
        while (end < line.size() && Letter(line[end])) ++end;
        const std::string kind = Lower(std::string_view(line).substr(dot + 1, end - dot - 1));
        if (std::ranges::find(kinds, kind) == std::end(kinds)) continue;
        size_t at = dot;
        while (at && !In("\\/:\"'<>|([{,", line[at - 1])) --at;
        while (at < dot && line[at] == ' ') ++at;
        const std::string_view name(line.data() + at, dot - at);
        if (name.empty() || (name.size() == 4 && std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; }))) continue;
        line.replace(at, dot - at, "<파일>");
        dot = at + std::string_view("<파일>").size();
    }
    for (const char* mark : {"IMG_", "PXL_", "DSC"})
        for (size_t at = 0; (at = line.find(mark, at)) != std::string::npos;) {
            size_t end = at;
            while (end < line.size() && (Letter(line[end]) || line[end] == '_' || line[end] == '-')) ++end;
            line.replace(at, end - at, "<파일>");
        }
}

// 끝의 most바이트. 줄 가운데에서 시작하지 않는다
std::string Tail(const fs::path& file, uintmax_t most) {
    std::error_code ec;
    const uintmax_t size = fs::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    if (ec || !in || !most) return {};
    std::string text(static_cast<size_t>(std::min(size, most)), '\0');
    in.seekg(static_cast<std::streamoff>(size - text.size()));
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(in.gcount()));
    if (size > most) text.erase(0, text.find('\n') + 1);
    return text;
}

// 이 PC의 사양 한 줄
std::string Computer() {
    auto registry = [](const wchar_t* key, const wchar_t* name) {
        wchar_t text[256]{};
        DWORD size = sizeof(text) - 2;
        RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, text, &size);
        std::string out = WideToUtf8(text);
        return out.substr(0, out.find_last_not_of(' ') + 1);
    };
    const std::string build = registry(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber");
    MEMORYSTATUSEX memory{sizeof(memory)};
    GlobalMemoryStatusEx(&memory);
    std::string out = std::format("Windows {} ({}) · {} · 메모리 {:.0f}GB", std::atoi(build.c_str()) >= 22000 ? 11 : 10, build,
                                  registry(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString"), memory.ullTotalPhys / 1073741824.0);
    if (const auto gpu = QueryGpuMemory()) out += std::format(" · {} {:.0f}GB (쓰는 중 {:.1f}GB), 드라이버 {}", gpu->name, gpu->totalGb, gpu->usedGb, gpu->driver);
    else out += " · NVIDIA 그래픽카드 없음";
    return out;
}

Json ReadJson(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return in ? Json::parse(in, nullptr, false) : Json();
}

}  // namespace

std::vector<std::string> BrokenFiles(const fs::path& appDir) {
    std::ifstream in(appDir / L"files.txt", std::ios::binary);
    if (!in) return {};
    std::map<std::string, uintmax_t> listed;
    for (std::string line; std::getline(in, line);) {
        if (line.ends_with('\r')) line.pop_back();
        uintmax_t size = 0;
        if (const auto [end, bad] = std::from_chars(line.data(), line.data() + line.size(), size); bad == std::errc() && *end == '\t') listed[end + 1] = size;
    }
    // 폴더를 훑으면 크기가 함께 나온다. 파일마다 묻는 것보다 훨씬 빠르다
    const fs::path root = appDir.parent_path();
    const size_t skip = root.wstring().size() + 1;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code bad;
        if (!it->is_regular_file(bad)) continue;
        std::wstring name = it->path().wstring().substr(skip);
        std::ranges::replace(name, L'\\', L'/');
        if (const auto found = listed.find(WideToUtf8(name)); found != listed.end() && it->file_size(bad) == found->second && !bad) listed.erase(found);
    }
    std::vector<std::string> out;
    for (const auto& [name, size] : listed) out.push_back(name);
    return out;
}

void CatchCrash(const fs::path& log) {
    std::error_code ec;
    fs::create_directories(log.parent_path(), ec);
    wcsncpy_s(g_log, log.c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(OnCrash);
    std::signal(SIGABRT, OnAbort);
}

void BeginRun(const fs::path& logDir) {
    std::error_code ec;
    fs::create_directories(logDir, ec);
    std::vector<fs::path> old;
    for (fs::directory_iterator it(logDir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().wstring().starts_with(L"running_")) old.push_back(it->path());
    for (const auto& file : old) {
        // 앱을 둘 켰으면 다른 쪽은 아직 돌고 있다. 번호는 다른 프로그램이 이어 쓰기도 하므로 이름도 본다
        const DWORD id = wcstoul(file.filename().c_str() + 8, nullptr, 10);
        wchar_t name[1024]{}, mine[1024]{};
        DWORD size = 1023;
        if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id)) {
            QueryFullProcessImageNameW(process, 0, name, &size);
            CloseHandle(process);
        }
        GetModuleFileNameW(nullptr, mine, 1023);
        if (id != GetCurrentProcessId() && fs::path(name).filename() == fs::path(mine).filename()) continue;
        fs::remove(file, ec);
        g_crashed = true;
    }
    g_running = logDir / std::format(L"running_{}", GetCurrentProcessId());
    std::ofstream(g_running) << "1";
}

void EndRun() {
    std::error_code ec;
    if (!g_running.empty()) fs::remove(g_running, ec);
}

bool CrashedBefore() { return std::exchange(g_crashed, false); }

Words PrivateWords(const std::vector<fs::path>& projects) {
    Words words;
    // 짧은 이름을 모두 바꾸면 다른 글까지 망가진다
    auto name = [&](const std::string& word, const std::string& to) {
        if (Utf8ToWide(word).size() >= 3) words.emplace_back(word, to);
    };
    wchar_t text[512]{};
    DWORD size = 511;
    if (GetUserNameW(text, &size)) name(WideToUtf8(text), "<사용자>");
    size = 511;
    if (GetComputerNameW(text, &size)) name(WideToUtf8(text), "<PC>");
    if (GetEnvironmentVariableW(L"USERPROFILE", text, 511)) name(Utf8(fs::path(text).filename()), "<사용자>");
    for (size_t i = 0; i < projects.size(); ++i) {
        const fs::path& dir = projects[i];
        const std::string to = std::format("<프로젝트 {}>", i + 1);
        words.emplace_back(Utf8(dir), to);
        name(Utf8(dir.filename()), to);
        // 넣은 사진과 내보낸 이름
        auto file = [&](const Json& path) {
            if (path.is_string()) name(Utf8(fs::path(Utf8ToWide(path.get<std::string>())).stem()), "<파일>");
        };
        if (const Json photos = ReadJson(dir / "01_photos/photos.json"); photos.is_object())
            for (const auto& p : photos.value("photos", Json::array()))
                if (p.is_object()) file(p.value("name", Json()));
        if (const Json made = ReadJson(dir / "07_texture/export.json"); made.is_object() && made.contains("name") && made["name"].is_string())
            name(made["name"].get<std::string>(), to);
    }
    return words;
}

std::string Hide(std::string text, Words words) {
    std::ranges::stable_sort(words, std::greater{}, [](const auto& w) { return w.first.size(); });  // 폴더 안의 폴더부터
    auto swap = [&](bool folders) {
        for (const auto& [word, to] : words)
            if (!word.empty() && (word.find_first_of("\\/") != std::string::npos) == folders) Replace(text, word, to);
    };
    swap(true);
    // 이름은 경로를 가린 뒤에 바꾼다. 먼저 바꾸면 경로가 거기에서 끊겨 뒤의 폴더 이름이 남는다
    std::string out;
    out.reserve(text.size());
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string line = text.substr(at, end - at);
        HidePaths(line);
        HideMedia(line);
        out.append(line).append("\n");
        at = end + 1;
    }
    text = std::move(out);
    swap(false);
    return text;
}

fs::path WriteReport(const fs::path& logDir, const std::vector<std::string>& broken, Words words) {
    constexpr uintmax_t kMost = 4 << 20;  // 메신저로 보낼 수 있는 크기
    const std::wstring me = names::kPackage;
    std::string text = std::format("{} {}\n{}\n프로그램 파일: {}\n", WideToUtf8(me), kAppVersion, Computer(),
                                   broken.empty() ? "모두 있음" : std::format("{}개가 없거나 망가짐", broken.size()));
    for (size_t i = 0; i < std::min<size_t>(broken.size(), 50); ++i) text += "  " + broken[i] + "\n";
    std::string log = Tail(logDir / (me + L".log"), kMost);
    if (log.size() < kMost / 4) log = Tail(logDir / (me + L".old.log"), kMost - log.size()) + log;
    // 예전에 연 프로젝트도 기록에 나온다. 지금은 없는 폴더일 수 있어 기록에서 바로 찾는다
    for (const std::string_view mark : {"프로젝트 열기: ", "프로젝트 생성: "})
        for (size_t at = 0; (at = log.find(mark, at)) != std::string::npos;) {
            const size_t from = at + mark.size();
            at = std::min(log.find_first_of("\r\n", from), log.size());
            const std::string dir = log.substr(from, at - from);
            if (std::ranges::find(words, dir, &Words::value_type::first) != words.end()) continue;
            words.emplace_back(dir, "<다른 프로젝트>");
            if (const std::string name = Utf8(fs::path(Utf8ToWide(dir)).filename()); Utf8ToWide(name).size() >= 3) words.emplace_back(name, "<다른 프로젝트>");
        }
    text += "\n---------- 작업 기록 ----------\n" + log;

    std::error_code ec;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(logDir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().wstring().starts_with(me + L"_log_")) old.push_back(it->path());
    for (const auto& file : old) fs::remove(file, ec);
    const auto now = std::chrono::floor<std::chrono::minutes>(std::chrono::current_zone()->to_local(std::chrono::system_clock::now()));
    const fs::path file = logDir / std::format(L"{}_log_{:%Y-%m-%d_%H%M}.txt", me, now);
    std::ofstream out(file, std::ios::binary);
    out << "\xEF\xBB\xBF" << Hide(std::move(text), words);
    if (!out.flush()) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요.");
    return file;
}

}  // namespace scan360::app::Trouble
