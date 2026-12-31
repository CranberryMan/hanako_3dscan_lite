// Spirula Studio 돌리기(학습, 면의 방향, 메시 뽑기)와 다듬은 기록을 메시에 다시 하기. 설명은 Splat.h와 SpirulaRun.h
#include <windows.h>

#include "scan360/Splat.h"

#include "scan360/ChildProcess.h"
#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include "ColmapUtil.h"
#include "ColorPly.h"
#include "SpirulaRun.h"
#include "StageHistory.h"

#include <colmap/mvs/mesh_simplification.h>
#include <colmap/util/ply.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <execution>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <numbers>
#include <numeric>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>

namespace scan360 {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace colmap_util;

namespace {

using Clock = std::chrono::steady_clock;
double Secs(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

Json ReadJsonOr(const fs::path& p, Json fallback) {
    std::ifstream f(p);
    if (!f) return fallback;
    try {
        return Json::parse(f);
    } catch (...) {
        return fallback;
    }
}

void WriteMeshView(const fs::path& path, const colmap::PlyMesh& m) {
    std::ofstream f(path, std::ios::binary);
    const uint32_t nv = static_cast<uint32_t>(m.vertices.size()), nf = static_cast<uint32_t>(m.faces.size());
    f.write(reinterpret_cast<const char*>(&nv), 4);
    f.write(reinterpret_cast<const char*>(&nf), 4);
    std::vector<uint8_t> vb(static_cast<size_t>(nv) * 16);
    for (size_t i = 0; i < nv; ++i) {
        const auto& v = m.vertices[i];
        const float xyz[3] = {v.x, v.y, v.z};
        const uint8_t rgba[4] = {v.r, v.g, v.b, 255};
        std::memcpy(&vb[i * 16], xyz, 12);
        std::memcpy(&vb[i * 16 + 12], rgba, 4);
    }
    f.write(reinterpret_cast<const char*>(vb.data()), static_cast<std::streamsize>(vb.size()));
    std::vector<uint32_t> ib(static_cast<size_t>(nf) * 3);
    for (size_t i = 0; i < nf; ++i) {
        ib[i * 3] = static_cast<uint32_t>(m.faces[i].vertex_idx1);
        ib[i * 3 + 1] = static_cast<uint32_t>(m.faces[i].vertex_idx2);
        ib[i * 3 + 2] = static_cast<uint32_t>(m.faces[i].vertex_idx3);
    }
    f.write(reinterpret_cast<const char*>(ib.data()), static_cast<std::streamsize>(ib.size() * 4));
    if (!f) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요: " + WideToUtf8(path.wstring()));
}

std::wstring Quote(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }

}  // namespace

unsigned long RunChildProcess(const fs::path& exe, const std::wstring& args, const fs::path& workDir,
                              const std::function<void(const std::string&)>& onLine, Progress& progress) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 1 << 16)) throw std::runtime_error("파이프를 만들 수 없음");
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));

    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writeEnd;
    si.hStdError = writeEnd;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = Quote(exe) + L" " + args;
    const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                   nullptr, workDir.c_str(), &si, &pi);
    CloseHandle(writeEnd);
    if (!ok) {
        const DWORD err = GetLastError();
        CloseHandle(readEnd);
        if (job) CloseHandle(job);
        throw std::runtime_error(std::format("프로그램을 실행할 수 없음 (오류 {}): {}", err, WideToUtf8(exe.wstring())));
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    // 읽기 스레드: \n 또는 \r로 끝나는 줄을 넘긴다 (진행 줄을 \r로 덮어쓰는 프로그램도 있다)
    std::thread reader([&] {
        std::string line;
        char buf[4096];
        DWORD n = 0;
        auto emit = [&] {
            try {
                if (!line.empty()) onLine(line);
            } catch (...) {  // 줄 하나를 못 읽었다고 앱이 끝나면 안 된다 (스레드 밖으로 던지면 terminate)
            }
            line.clear();
        };
        while (ReadFile(readEnd, buf, sizeof(buf), &n, nullptr) && n > 0) {
            for (DWORD i = 0; i < n; ++i) {
                const char c = buf[i];
                if (c == '\n' || c == '\r') emit();
                else line.push_back(c);
            }
        }
        emit();
    });

    bool cancelled = false;
    while (WaitForSingleObject(pi.hProcess, 200) == WAIT_TIMEOUT) {
        if (!progress.Cancelled()) continue;
        cancelled = true;
        if (job) TerminateJobObject(job, 1);
        else TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 10000);
        break;
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    reader.join();
    CloseHandle(readEnd);
    if (job) CloseHandle(job);
    if (cancelled) throw CancelledError();
    return code;
}

namespace {

constexpr size_t kViewerFaces = 2'000'000;  // 3D 화면에는 이만큼까지 줄여서 보여 준다

// splat.json의 modes.<run>를 바꿔 쓰고 전체를 돌려준다
void SaveSummary(const fs::path& work, const std::string& run, const Json& summary) {
    Json all = ReadJsonOr(work / "splat.json", Json::object());
    if (!all.is_object()) all = Json::object();
    all["modes"][run] = summary;
    all["last"] = run;
    all["updated"] = summary["updated"];
    history::Save(work / "runs" / run / "scan360.json", summary.dump(2));
    history::Save(work / "splat.json", all.dump(2));
}

// ---------- 스플랫 PLY (binary_little_endian, vertex 요소 하나) ----------
struct SplatPly {
    std::string header;                   // "end_header\n"까지
    std::vector<std::string> properties;  // "float x" …
    size_t stride = 0, xOffset = 0, count = 0;
    std::vector<uint8_t> data;
};

SplatPly ReadSplatPly(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("스플랫 파일을 열 수 없음: " + WideToUtf8(p.wstring()));
    SplatPly s;
    std::string line;
    bool binaryLE = false, inVertex = false;
    int elements = 0;
    std::map<std::string, size_t> offsetOf;
    while (std::getline(f, line)) {
        s.header += line + "\n";
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "end_header") break;
        std::istringstream ls(line);
        std::string a, b, c;
        ls >> a >> b >> c;
        if (a == "format") binaryLE = b == "binary_little_endian";
        else if (a == "element") {
            ++elements;
            inVertex = b == "vertex";
            if (inVertex) s.count = std::stoull(c);
        } else if (a == "property" && inVertex) {
            static const std::map<std::string, size_t> sizes{{"float", 4}, {"float32", 4}, {"double", 8}, {"float64", 8},
                                                              {"uchar", 1}, {"uint8", 1}, {"char", 1}, {"int8", 1},
                                                              {"short", 2}, {"ushort", 2}, {"int16", 2}, {"uint16", 2},
                                                              {"int", 4}, {"uint", 4}, {"int32", 4}, {"uint32", 4}};
            const auto it = sizes.find(b);
            if (it == sizes.end()) throw std::runtime_error("스플랫 파일의 속성 형식을 모름: " + line);
            offsetOf[c] = s.stride;
            s.properties.push_back(b + " " + c);
            s.stride += it->second;
        }
    }
    if (!binaryLE || elements != 1 || s.count == 0 || !offsetOf.contains("x") || offsetOf["y"] != offsetOf["x"] + 4 ||
        offsetOf["z"] != offsetOf["x"] + 8 || s.properties.empty() || !s.properties[0].starts_with("float"))
        throw std::runtime_error("지원하지 않는 스플랫 파일 형식: " + WideToUtf8(p.wstring()));
    s.xOffset = offsetOf["x"];
    s.data.resize(s.count * s.stride);
    f.read(reinterpret_cast<char*>(s.data.data()), static_cast<std::streamsize>(s.data.size()));
    if (static_cast<size_t>(f.gcount()) != s.data.size()) throw std::runtime_error("스플랫 파일이 잘려 있음: " + WideToUtf8(p.wstring()));
    return s;
}

void WriteSplatPly(const fs::path& p, const SplatPly& s) {
    std::string header;
    std::istringstream hs(s.header);
    std::string line;
    while (std::getline(hs, line)) {
        if (line.starts_with("element vertex")) line = std::format("element vertex {}", s.count);
        header += line + "\n";
    }
    std::ofstream f(p, std::ios::binary);
    f.write(header.data(), static_cast<std::streamsize>(header.size()));
    f.write(reinterpret_cast<const char*>(s.data.data()), static_cast<std::streamsize>(s.count * s.stride));
    if (!f) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요: " + WideToUtf8(p.wstring()));
}

// 표면을 덮는 몫(불투명도 × 넓이)이 큰 스플랫부터 keep개만 남긴다. 작고 흐린 것이 많아서 40%만 남겨도 덮는 넓이는 98%다 (136만 개)
void ThinSplats(const fs::path& from, const fs::path& to, size_t keep) {
    SplatPly s = ReadSplatPly(from);
    const auto at = [&](const std::string& name) {
        const auto it = std::find(s.properties.begin(), s.properties.end(), "float " + name);
        if (it == s.properties.end() || s.stride != s.properties.size() * 4)
            throw std::runtime_error("지원하지 않는 스플랫 파일 형식: " + WideToUtf8(from.wstring()));
        return static_cast<size_t>(it - s.properties.begin()) * 4;
    };
    const size_t opacity = at("opacity"), scale = at("scale_0");
    std::vector<std::pair<float, uint32_t>> order(s.count);
    for (size_t i = 0; i < s.count; ++i) {
        const uint8_t* p = s.data.data() + i * s.stride;
        float o, e[3];
        std::memcpy(&o, p + opacity, 4), std::memcpy(e, p + scale, 12);
        std::sort(e, e + 3);
        const float share = e[1] + e[2] - std::log1p(std::exp(-o));  // 로그
        order[i] = {share > -1e30f ? share : -1e30f, static_cast<uint32_t>(i)};
    }
    keep = std::min(keep, s.count);
    std::nth_element(order.begin(), order.begin() + static_cast<ptrdiff_t>(keep), order.end(), std::greater<>());
    order.resize(keep);
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    for (size_t i = 0; i < keep; ++i) std::memmove(s.data.data() + i * s.stride, s.data.data() + order[i].second * s.stride, s.stride);
    s.count = keep;
    s.data.resize(keep * s.stride);
    WriteSplatPly(to, s);
}

// Spirula가 학습 폴더에 남기는 기록. 메시를 뽑을 때 이것을 보고 어느 사진으로 배웠는지 안다
constexpr const char* kRunNotes[] = {"config.json", "scene_transform.json", "run.json"};

// spirula mesh <input> → run/mesh.ply. input은 따옴표 친 입력과 덧붙일 인자, ply는 메모리가 모자랄 때 줄여 쓸 스플랫.
void MeshFromSplats(const fs::path& exe, std::wstring input, const fs::path& ply, const fs::path& run, const fs::path& work, Progress& progress) {
    const std::regex camRe(R"(cameras rendered: (\d+)/(\d+))"),
        full(R"((\d+) Gaussians exceed meshing limits: \d+ samples = (\d+) Gaussians)");
    const fs::path meshPath = run / "mesh.ply", thin = run / "thin";
    const auto tMesh = Clock::now();
    std::error_code ec;
    for (int again = 0;; ++again) {
        const std::wstring margs = L"mesh " + input + L" --lang en --format ply --color vertex --output " + Quote(run / "mesh");
        Log::Info("[Spirula] " + WideToUtf8(margs));
        std::string lastErr;
        const DWORD meshCode = RunChildProcess(exe, margs, work, [&](const std::string& line) {
            std::smatch m;
            if (std::regex_search(line, m, camRe)) {
                const double a = std::stod(m[1].str()), b = std::max(1.0, std::stod(m[2].str()));
                progress.Report("mesh", 0.5 + 0.4 * a / b, std::format("메시 색 입히기 {:.0f}/{:.0f} · {}", a, b,
                                                                       FormatSeconds(Secs(tMesh, Clock::now()))));
                return;
            }
            progress.Report("mesh", 0.3, std::format("메시 추출 · {}", FormatSeconds(Secs(tMesh, Clock::now()))));
            if (line.find("rror") != std::string::npos) lastErr = line;
            if (line.find("stats:") != std::string::npos || line.find("wrote:") != std::string::npos || line.find("done:") != std::string::npos)
                Log::Info("[Spirula] " + line);
        }, progress);
        if (meshCode == 0 && fs::exists(meshPath)) break;
        // Spirula는 그때 비어 있는 PC 메모리로 한도를 정하고, 넘으면 시작하지 않는다 (빈 메모리 5GB에 175만 개쯤). 배운 것을
        // 버리지 않게, 들어갈 만큼만 남겨 다시 한다. 다른 프로그램 몫으로 한도의 1/5은 비워 둔다
        std::smatch m;
        if (again == 3 || !std::regex_search(lastErr, m, full))
            throw std::runtime_error(std::format("Spirula 메시 추출 실패 (종료 코드 {}){}", meshCode, lastErr.empty() ? "" : ": " + lastErr));
        const size_t keep = std::stoull(m[2].str()) * 4 / 5;
        if (keep < 400'000) throw std::runtime_error("메모리가 모자라 메시를 만들 수 없음. 다른 프로그램을 닫고 다시 실행하세요");
        progress.Report("mesh", 0.1, "메모리에 맞게 스플랫을 줄이는 중", true);
        Log::Info(std::format("[Spirula] 메모리가 모자라 스플랫 {}개 가운데 {}개로 메시를 만듦", m[1].str(), keep));
        fs::remove_all(thin, ec);
        fs::create_directories(thin);
        ThinSplats(ply, thin / ply.filename(), keep);
        for (const char* name : kRunNotes)
            if (fs::exists(run / name)) fs::copy_file(run / name, thin / name);
        input = Quote(fs::exists(thin / "config.json") ? thin : thin / ply.filename()) + input.substr(input.find(L"\"", 1) + 1);  // 덧붙인 인자는 그대로
    }
    fs::remove_all(thin, ec);
}

// 학습에 늘 붙이는 것. 웹 뷰어를 열지 않고, 끝날 때만 저장한다. 기본값은 2,000단계마다 이어하기 파일까지 쓰는데(600만 개면 한 번에 3.5GB) 앱은 그것을 읽지 않는다
constexpr const wchar_t* kTrainCommon = L" --disable-viewer 1 --steps-per-save -1";

// spirula train을 돌리며 진행률을 알린다. 실패 시 마지막 오류 줄을 lastErr에 남긴다.
DWORD TrainSpirula(const fs::path& exe, const std::wstring& args, const fs::path& work, Progress& progress, std::string& lastErr) {
    const std::regex stepRe(R"(^step\s+(\d+)/(\d+).*ETA ([0-9:.]+|--:--))");
    int lastLoggedPct = -1;
    const auto tTrain = Clock::now();
    return RunChildProcess(exe, args, work, [&](const std::string& line) {
        std::smatch m;
        if (std::regex_search(line, m, stepRe)) {
            const double a = std::stod(m[1].str()), b = std::max(1.0, std::stod(m[2].str()));
            std::string eta = m[3].str();  // 00:05:57.980 → 5:57
            if (const auto dot = eta.find('.'); dot != std::string::npos) eta.resize(dot);
            while (eta.size() > 4 && (eta.starts_with("00:") || eta.starts_with("0"))) eta.erase(0, eta.starts_with("00:") ? 3 : 1);
            progress.Report("train", a / b, std::format("{:.0f}/{:.0f}단계 · 경과 {} · 남은 시간 {}", a, b,
                                                        FormatSeconds(Secs(tTrain, Clock::now())), eta));
            const int pct = static_cast<int>(a / b * 10);
            if (pct != lastLoggedPct) { lastLoggedPct = pct; Log::Debug("[Spirula] " + line); }
            return;
        }
        if (line.starts_with("Loading images")) {
            progress.Report("train", 0, "사진 불러오는 중 " + line.substr(15));
            return;
        }
        if (line.find("rror") != std::string::npos || line.find("failed") != std::string::npos) lastErr = line;
        Log::Info("[Spirula] " + line);
    }, progress);
}

size_t CountFiles(const fs::path& d, const std::wstring& ext) {
    size_t n = 0;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec) && it->path().extension() == ext) ++n;
    return n;
}

}  // namespace

// 다듬은 기록이 지금 찍은 자리와 다른 좌표에서 만든 것인지. 찍은 자리를 다시 계산하면 좌표의 원점, 방향, 크기가 모두 바뀐다
static bool OldCoordinates(const fs::path& dir) {
    const fs::path file = dir / "06_splat/sculpt.json", cameras = dir / "04_sfm/sparse/0/images.bin";
    const Json j = ReadJsonOr(file, nullptr);
    if (!j.is_object() || !fs::exists(cameras)) return false;
    const auto now = fs::last_write_time(cameras);
    if (j.contains("sfm")) return j.at("sfm") != static_cast<int64_t>(now.time_since_epoch().count());
    return fs::last_write_time(file) < now;  // 좌표계를 적지 않던 때의 기록
}

// ---------- 다듬기 (sculpt.json). 계산은 ui/sculpt.js와 같게 (함께 고칠 것) ----------
namespace {

struct SculptOp {
    enum Kind { Raise, Lower, Flatten, Smooth, Select, Cut, Islands, Fill, FillAll } kind = Smooth;
    enum Shape { Sphere, Lasso, Selected, Nothing } shape = Sphere;
    double c[3]{}, n[3]{}, r = 0, s = 0, d = 0, max = 0;
    std::vector<std::array<double, 3>> ps;  // fill: 구멍마다 테두리 근처 한 점
    double m[16]{};
    std::vector<std::array<double, 2>> poly;
    int min = 0;
    // 고르기: 더하기인지, 뒤쪽까지인지, 화면을 나눈 칸 수
    bool add = false, deep = false;
    int across = 0, down = 0;
};

std::vector<SculptOp> ParseSculptOps(const Json& j) {
    std::vector<SculptOp> out;
    if (!j.is_object()) return out;
    try {
        if (!j.contains("ops") || !j["ops"].is_array()) throw std::runtime_error("ops 배열이 없음");
        auto num = [](const Json& o, const char* k) {
            const double v = o.at(k).get<double>();
            if (!std::isfinite(v)) throw std::runtime_error(std::string(k) + "가 숫자가 아님");
            return v;
        };
        auto vec = [](const Json& o, const char* k, double* v, size_t n) {
            const Json& a = o.at(k);
            if (!a.is_array() || a.size() != n) throw std::runtime_error(std::format("{}는 숫자 {}개여야 함", k, n));
            for (size_t i = 0; i < n; ++i) {
                v[i] = a[i].get<double>();
                if (!std::isfinite(v[i])) throw std::runtime_error(std::string(k) + "가 숫자가 아님");
            }
        };
        auto lasso = [&](const Json& o, SculptOp& op) {
            op.shape = SculptOp::Lasso;
            vec(o, "m", op.m, 16);
            const Json& poly = o.at("poly");
            if (!poly.is_array() || poly.size() < 3) throw std::runtime_error("올가미 점이 3개보다 적음");
            for (const auto& q : poly) {
                if (!q.is_array() || q.size() != 2) throw std::runtime_error("올가미 점 형식 오류");
                op.poly.push_back({q[0].get<double>(), q[1].get<double>()});
            }
        };
        auto ball = [&](const Json& o, SculptOp& op) {
            op.shape = SculptOp::Sphere;
            vec(o, "c", op.c, 3);
            op.r = num(o, "r");
            if (!(op.r > 0)) throw std::runtime_error("반지름이 0 이하");
        };
        for (const auto& o : j["ops"]) {
            SculptOp op;
            const std::string k = o.value("op", std::string());
            if (k == "select") {
                op.kind = SculptOp::Select;
                op.add = o.value("add", 0) != 0;
                if (o.value("none", 0)) {
                    op.shape = SculptOp::Nothing;
                } else if (o.contains("poly")) {
                    lasso(o, op);
                    op.across = o.at("w").get<int>();
                    op.down = o.at("h").get<int>();
                    if (op.across < 1 || op.down < 1 || op.across > 8192 || op.down > 8192) throw std::runtime_error("올가미 화면 크기가 잘못됨");
                    op.deep = o.value("deep", 0) != 0;
                } else {
                    ball(o, op);
                }
            } else if (k == "cut") {
                op.kind = SculptOp::Cut;
                const std::string shape = o.value("shape", std::string());
                if (shape == "sphere") {
                    ball(o, op);
                } else if (shape == "selected") {
                    op.shape = SculptOp::Selected;
                } else if (shape == "lasso") {
                    lasso(o, op);
                } else {
                    throw std::runtime_error("알 수 없는 자르기 모양 " + shape);
                }
            } else if (k == "islands") {
                op.kind = SculptOp::Islands;
                op.min = std::max(1, o.at("min").get<int>());
            } else if (k == "fill") {
                op.kind = SculptOp::Fill;
                if (o.contains("ps")) {
                    if (!o["ps"].is_array() || o["ps"].empty()) throw std::runtime_error("ps가 빈 목록");
                    for (const auto& q : o["ps"]) {
                        std::array<double, 3> p{};
                        if (!q.is_array() || q.size() != 3) throw std::runtime_error("ps 점 형식 오류");
                        for (size_t i = 0; i < 3; ++i) p[i] = q[i].get<double>();
                        op.ps.push_back(p);
                    }
                } else {
                    std::array<double, 3> p{};
                    vec(o, "p", p.data(), 3);
                    op.ps.push_back(p);
                }
            } else if (k == "fillAll") {
                op.kind = SculptOp::FillAll;
                op.max = num(o, "max");
            } else {
                op.kind = k == "raise" ? SculptOp::Raise : k == "lower" ? SculptOp::Lower : k == "flatten" ? SculptOp::Flatten
                        : k == "smooth" ? SculptOp::Smooth : throw std::runtime_error("알 수 없는 op " + k);
                op.s = std::clamp(num(o, "s"), 0.0, 1.0);
                vec(o, "c", op.c, 3);
                op.r = num(o, "r");
                if (!(op.r > 0)) throw std::runtime_error("붓 반지름이 0 이하");
                if (op.kind != SculptOp::Smooth) vec(o, "n", op.n, 3);
                if (op.kind == SculptOp::Flatten) op.d = num(o, "d");
            }
            out.push_back(std::move(op));
        }
    } catch (const Json::exception& e) {
        throw std::runtime_error(std::string("sculpt.json 형식 오류: ") + e.what());
    } catch (const std::runtime_error& e) {
        throw std::runtime_error(std::string("sculpt.json 형식 오류: ") + e.what());
    }
    return out;
}

double Falloff(double t) { return t >= 1 ? 0 : (1 - t * t) * (1 - t * t); }

using V3 = std::array<double, 3>;
double Dist3(const V3& a, const V3& b) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); }

bool PointInPoly(double x, double y, const std::vector<std::array<double, 2>>& poly) {
    bool inside = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const double xi = poly[i][0], yi = poly[i][1], xj = poly[j][0], yj = poly[j][1];
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) inside = !inside;
    }
    return inside;
}

// 메시를 다듬기 기록대로 고친다 (ui/sculpt.js의 MeshSculpt와 같은 계산)
constexpr double kFillBudget = 150000;  // 구멍 하나에 새 정점을 대략 이만큼까지 (ui/sculpt.js FILL_BUDGET)
constexpr size_t kFillMaxRim = 200000;  // 테두리 점이 이보다 많은 고리는 메우지 않음 (FILL_MAX_RIM)

class MeshSculptor {
public:
    explicit MeshSculptor(const colmap::PlyMesh& m) : nv_(m.vertices.size()), nf_(m.faces.size()) {
        P_.resize(nv_ * 3);
        col_.resize(nv_ * 3);
        for (size_t i = 0; i < nv_; ++i) {
            const auto& v = m.vertices[i];
            P_[i * 3] = v.x, P_[i * 3 + 1] = v.y, P_[i * 3 + 2] = v.z;
            col_[i * 3] = v.r, col_[i * 3 + 1] = v.g, col_[i * 3 + 2] = v.b;
        }
        orig_ = P_;
        idx_.resize(nf_ * 3);
        for (size_t f = 0; f < nf_; ++f) {
            idx_[f * 3] = static_cast<uint32_t>(m.faces[f].vertex_idx1);
            idx_[f * 3 + 1] = static_cast<uint32_t>(m.faces[f].vertex_idx2);
            idx_[f * 3 + 2] = static_cast<uint32_t>(m.faces[f].vertex_idx3);
        }
        alive_.assign(nf_, 1);
        sel_.assign(nf_, 0);
        BuildTopo();
        BuildGrid();
    }

    size_t Apply(const SculptOp& op) {
        switch (op.kind) {
            case SculptOp::Select: return Select(op);
            case SculptOp::Cut: return Cut(op);
            case SculptOp::Islands: return Islands(op.min);
            case SculptOp::Fill: return FillAt(op.ps);
            case SculptOp::FillAll: return FillAll(op.max);
            default: break;
        }
        std::vector<uint32_t> vs;
        std::vector<double> ws;
        Query(op.c, op.r, [&](uint32_t v, double dist) { vs.push_back(v); ws.push_back(Falloff(dist / op.r)); });
        if (vs.empty()) return 0;
        if (op.kind == SculptOp::Smooth) {
            std::vector<double> tgt(vs.size() * 3);
            for (size_t k = 0; k < vs.size(); ++k) Avg(vs[k], &tgt[k * 3]);
            for (size_t k = 0; k < vs.size(); ++k) {
                const double w = ws[k] * op.s;
                for (int j = 0; j < 3; ++j) Set(vs[k], j, Get(vs[k], j) + (tgt[k * 3 + j] - Get(vs[k], j)) * w);
            }
        } else if (op.kind == SculptOp::Raise || op.kind == SculptOp::Lower) {
            const double amt = op.r * 0.1 * op.s * (op.kind == SculptOp::Lower ? -1 : 1);
            for (size_t k = 0; k < vs.size(); ++k)
                for (int j = 0; j < 3; ++j) Set(vs[k], j, Get(vs[k], j) + op.n[j] * (ws[k] * amt));
        } else {  // Flatten
            for (size_t k = 0; k < vs.size(); ++k) {
                const uint32_t v = vs[k];
                const double h = op.n[0] * Get(v, 0) + op.n[1] * Get(v, 1) + op.n[2] * Get(v, 2) - op.d;
                const double w = h * op.s * ws[k];
                for (int j = 0; j < 3; ++j) Set(v, j, Get(v, j) - op.n[j] * w);
            }
        }
        Touched(vs);
        return vs.size();
    }

    // 살아 있는 삼각형과 쓰인 정점만 내보낸다
    void Export(colmap::PlyMesh& m) const {
        std::vector<int64_t> remap(nv_, -1);
        m.vertices.clear();
        m.faces.clear();
        for (size_t f = 0; f < nf_; ++f) {
            if (!alive_[f]) continue;
            size_t ids[3];
            for (int j = 0; j < 3; ++j) {
                const uint32_t v = idx_[f * 3 + j];
                if (remap[v] < 0) {
                    remap[v] = static_cast<int64_t>(m.vertices.size());
                    m.vertices.emplace_back(P_[v * 3], P_[v * 3 + 1], P_[v * 3 + 2], col_[v * 3], col_[v * 3 + 1], col_[v * 3 + 2]);
                }
                ids[j] = static_cast<size_t>(remap[v]);
            }
            m.faces.emplace_back(ids[0], ids[1], ids[2]);
        }
    }

private:
    double Get(uint32_t v, int j) const { return P_[static_cast<size_t>(v) * 3 + j]; }
    void Set(uint32_t v, int j, double x) { P_[static_cast<size_t>(v) * 3 + j] = static_cast<float>(x); }
    V3 Pos(uint32_t v) const { return {Get(v, 0), Get(v, 1), Get(v, 2)}; }

    void BuildTopo() {
        vfStart_.assign(nv_ + 1, 0);
        for (size_t i = 0; i < nf_ * 3; ++i) vfStart_[idx_[i] + 1]++;
        for (size_t i = 0; i < nv_; ++i) vfStart_[i + 1] += vfStart_[i];
        std::vector<uint32_t> fill(vfStart_.begin(), vfStart_.end() - 1);
        vfList_.resize(nf_ * 3);
        for (size_t i = 0; i < nf_ * 3; ++i) vfList_[fill[idx_[i]]++] = static_cast<uint32_t>(i / 3);
    }

    void BuildGrid() {
        double lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
        for (size_t i = 0; i < nv_; ++i)
            for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], double(orig_[i * 3 + a])), hi[a] = std::max(hi[a], double(orig_[i * 3 + a]));
        const double ext = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-6});
        const int n = std::clamp(static_cast<int>(std::lround(std::cbrt(nv_ / 4.0))), 16, 128);
        cell_ = ext / n;
        for (int a = 0; a < 3; ++a) lo_[a] = lo[a], dim_[a] = std::max(1, static_cast<int>(std::floor((hi[a] - lo[a]) / cell_)) + 1);
        const size_t cells = static_cast<size_t>(dim_[0]) * dim_[1] * dim_[2];
        std::vector<uint32_t> cellOf(nv_);
        for (size_t i = 0; i < nv_; ++i) {
            int c[3];
            for (int a = 0; a < 3; ++a) c[a] = std::min(dim_[a] - 1, static_cast<int>(std::floor((orig_[i * 3 + a] - lo_[a]) / cell_)));
            cellOf[i] = static_cast<uint32_t>((static_cast<size_t>(c[2]) * dim_[1] + c[1]) * dim_[0] + c[0]);
        }
        gStart_.assign(cells + 1, 0);
        for (uint32_t c : cellOf) gStart_[c + 1]++;
        for (size_t i = 0; i < cells; ++i) gStart_[i + 1] += gStart_[i];
        std::vector<uint32_t> fill(gStart_.begin(), gStart_.end() - 1);
        gIds_.resize(nv_);
        for (size_t i = 0; i < nv_; ++i) gIds_[fill[cellOf[i]]++] = static_cast<uint32_t>(i);
    }

    template <class F>
    void Query(const double* c, double R, F&& fn) const {
        const double reach = R + maxMove_;
        int a[3], b[3];
        for (int k = 0; k < 3; ++k) {
            a[k] = std::max(0, static_cast<int>(std::floor((c[k] - reach - lo_[k]) / cell_)));
            b[k] = std::min(dim_[k] - 1, static_cast<int>(std::floor((c[k] + reach - lo_[k]) / cell_)));
        }
        const double R2 = R * R;
        for (int z = a[2]; z <= b[2]; ++z)
            for (int y = a[1]; y <= b[1]; ++y)
                for (int x = a[0]; x <= b[0]; ++x) {
                    const size_t ci = (static_cast<size_t>(z) * dim_[1] + y) * dim_[0] + x;
                    for (uint32_t k = gStart_[ci]; k < gStart_[ci + 1]; ++k) {
                        const uint32_t v = gIds_[k];
                        const double dx = Get(v, 0) - c[0], dy = Get(v, 1) - c[1], dz = Get(v, 2) - c[2];
                        const double d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 <= R2) fn(v, std::sqrt(d2));
                    }
                }
    }

    void Avg(uint32_t v, double* out) const {
        double s[3] = {0, 0, 0};
        int n = 0;
        for (uint32_t k = vfStart_[v]; k < vfStart_[v + 1]; ++k) {
            if (!alive_[vfList_[k]]) continue;
            const size_t f = static_cast<size_t>(vfList_[k]) * 3;
            for (int j = 0; j < 3; ++j) {
                const uint32_t u = idx_[f + j];
                if (u == v) continue;
                for (int a = 0; a < 3; ++a) s[a] += Get(u, a);
                ++n;
            }
        }
        for (int a = 0; a < 3; ++a) out[a] = n ? s[a] / n : Get(v, a);
    }

    V3 Centroid(size_t f) const {
        V3 c{};
        for (int j = 0; j < 3; ++j)
            for (int a = 0; a < 3; ++a) c[a] += Get(idx_[f * 3 + j], a) / 3;
        return c;
    }

    size_t Kill(const std::vector<size_t>& faces) {
        for (size_t f : faces) alive_[f] = sel_[f] = 0;
        return faces.size();
    }

    // 무게 중심이 c에서 r 안인 면
    std::vector<size_t> Within(const double* c, double r) const {
        std::vector<size_t> cand, out;
        Query(c, r * 1.5, [&](uint32_t v, double) {
            for (uint32_t k = vfStart_[v]; k < vfStart_[v + 1]; ++k) cand.push_back(vfList_[k]);
        });
        std::sort(cand.begin(), cand.end());
        cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
        for (size_t f : cand)
            if (alive_[f] && Dist3(Centroid(f), {c[0], c[1], c[2]}) <= r) out.push_back(f);
        return out;
    }

    // ---------- 고르기 (sculpt.js의 #select, #lassoed, #depths, polyCells와 식의 순서까지 같다) ----------
    size_t Select(const SculptOp& op) {
        if (op.shape == SculptOp::Nothing) {
            const auto n = static_cast<size_t>(std::count(sel_.begin(), sel_.end(), uint8_t{1}));
            std::fill(sel_.begin(), sel_.end(), uint8_t{0});
            return n;
        }
        size_t n = 0;
        for (size_t f : op.shape == SculptOp::Lasso ? Lassoed(op) : Within(op.c, op.r))
            if (sel_[f] != static_cast<uint8_t>(op.add)) sel_[f] = op.add, ++n;
        return n;
    }

    // 다각형(화면 정규 좌표)이 덮는 칸. 선이 겹쳐도 안이면 안으로 친다
    static std::vector<uint8_t> PolyCells(const std::vector<std::array<double, 2>>& poly, int W, int H) {
        std::vector<uint8_t> out(static_cast<size_t>(W) * H, 0);
        std::vector<std::pair<double, int>> at;
        for (int j = 0; j < H; ++j) {
            const double y = 1 - (j + 0.5) / H * 2;
            at.clear();
            for (size_t a = 0, b = poly.size() - 1; a < poly.size(); b = a++) {
                const auto [xa, ya] = poly[a];
                const auto [xb, yb] = poly[b];
                if ((ya > y) != (yb > y)) at.push_back({(xb - xa) * (y - ya) / (yb - ya) + xa, ya > yb ? 1 : -1});
            }
            std::sort(at.begin(), at.end());
            int turn = 0;
            for (size_t k = 0; k + 1 < at.size(); ++k) {
                turn += at[k].second;
                if (!turn) continue;
                const double from = std::max(0.0, std::ceil((at[k].first + 1) / 2 * W - 0.5));
                const double to = std::min(W - 1.0, std::floor((at[k + 1].first + 1) / 2 * W - 0.5));
                if (from <= to) std::fill(out.begin() + static_cast<ptrdiff_t>(j) * W + static_cast<ptrdiff_t>(from), out.begin() + static_cast<ptrdiff_t>(j) * W + static_cast<ptrdiff_t>(to) + 1, uint8_t{1});
            }
        }
        return out;
    }

    // 화면을 W×H칸으로 나누어, 칸마다 맨 앞에 보이는 면까지의 거리를 1/거리로 적는다 (0 = 아무것도 없음)
    std::vector<float> Depths(const double* m, int W, int H) const {
        std::vector<float> near_(static_cast<size_t>(W) * H, 0.f);
        std::vector<double> X(nv_), Y(nv_), I(nv_);  // 화면의 자리, 1/거리 (0 = 눈 뒤)
        for (uint32_t v = 0; v < nv_; ++v) {
            const double x = Get(v, 0), y = Get(v, 1), z = Get(v, 2), w = m[3] * x + m[7] * y + m[11] * z + m[15];
            if (w <= 1e-9 || m[2] * x + m[6] * y + m[10] * z + m[14] < -w) continue;
            X[v] = ((m[0] * x + m[4] * y + m[8] * z + m[12]) / w * 0.5 + 0.5) * W;
            Y[v] = (0.5 - (m[1] * x + m[5] * y + m[9] * z + m[13]) / w * 0.5) * H;
            I[v] = 1 / w;
        }
        for (size_t f = 0; f < nf_; ++f) {
            if (!alive_[f]) continue;
            const uint32_t a = idx_[f * 3], b = idx_[f * 3 + 1], c = idx_[f * 3 + 2];
            if (I[a] == 0 || I[b] == 0 || I[c] == 0) continue;
            const double ax = X[a], ay = Y[a], bx = X[b], by = Y[b], cx = X[c], cy = Y[c];
            const double x0 = std::max(0.0, std::ceil(std::min({ax, bx, cx}) - 0.5)), x1 = std::min(W - 1.0, std::floor(std::max({ax, bx, cx}) - 0.5));
            const double y0 = std::max(0.0, std::ceil(std::min({ay, by, cy}) - 0.5)), y1 = std::min(H - 1.0, std::floor(std::max({ay, by, cy}) - 0.5));
            if (x0 > x1 || y0 > y1) continue;
            const double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (area == 0) continue;
            for (int j = static_cast<int>(y0); j <= static_cast<int>(y1); ++j)
                for (int i = static_cast<int>(x0); i <= static_cast<int>(x1); ++i) {
                    const double x = i + 0.5, y = j + 0.5;
                    const double p = ((bx - x) * (cy - y) - (by - y) * (cx - x)) / area, q = ((cx - x) * (ay - y) - (cy - y) * (ax - x)) / area, r = 1 - p - q;
                    if (p < 0 || q < 0 || r < 0) continue;
                    const double d = p * I[a] + q * I[b] + r * I[c];
                    float& at = near_[static_cast<size_t>(j) * W + i];
                    if (d > at) at = static_cast<float>(d);
                }
        }
        return near_;
    }

    // 올가미 안의 면. deep이 아니면 맨 앞에 보이는 것만
    std::vector<size_t> Lassoed(const SculptOp& op) const {
        const double* m = op.m;
        const int W = op.across, H = op.down;
        const std::vector<uint8_t> inside = PolyCells(op.poly, W, H);
        const std::vector<float> seen = op.deep ? std::vector<float>() : Depths(m, W, H);
        const double slack = 1 - 3 / (std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]) * H);  // 화면 한 칸 반만큼 뒤까지는 같은 면으로 친다 (자잘하게 팬 곳)
        std::vector<size_t> out;
        for (size_t f = 0; f < nf_; ++f) {
            if (!alive_[f]) continue;
            const uint32_t a = idx_[f * 3], b = idx_[f * 3 + 1], c = idx_[f * 3 + 2];
            const double x = (Get(a, 0) + Get(b, 0) + Get(c, 0)) / 3, y = (Get(a, 1) + Get(b, 1) + Get(c, 1)) / 3, z = (Get(a, 2) + Get(b, 2) + Get(c, 2)) / 3;
            const double w = m[3] * x + m[7] * y + m[11] * z + m[15];
            if (w <= 1e-9 || m[2] * x + m[6] * y + m[10] * z + m[14] < -w) continue;
            const double i = std::floor(((m[0] * x + m[4] * y + m[8] * z + m[12]) / w * 0.5 + 0.5) * W);
            const double j = std::floor((0.5 - (m[1] * x + m[5] * y + m[9] * z + m[13]) / w * 0.5) * H);
            if (i < 0 || j < 0 || i >= W || j >= H) continue;
            const int col = static_cast<int>(i), row = static_cast<int>(j);
            if (!inside[static_cast<size_t>(row) * W + col]) continue;
            if (!op.deep) {  // 둘레 아홉 칸 가운데 가장 먼 것보다도 뒤에 있으면 가려진 것이다
                float farthest = INFINITY;
                for (int q = std::max(0, row - 1); q <= std::min(H - 1, row + 1); ++q)
                    for (int p = std::max(0, col - 1); p <= std::min(W - 1, col + 1); ++p) farthest = std::min(farthest, seen[static_cast<size_t>(q) * W + p]);
                if (w * slack * farthest > 1) continue;
            }
            out.push_back(f);
        }
        return out;
    }

    size_t Cut(const SculptOp& op) {
        std::vector<size_t> out;
        if (op.shape == SculptOp::Sphere) {
            out = Within(op.c, op.r);
        } else if (op.shape == SculptOp::Selected) {
            for (size_t f = 0; f < nf_; ++f)
                if (sel_[f]) out.push_back(f);
        } else {
            for (size_t f = 0; f < nf_; ++f) {
                if (!alive_[f]) continue;
                const V3 c = Centroid(f);
                const double* m = op.m;
                const double w = m[3] * c[0] + m[7] * c[1] + m[11] * c[2] + m[15];
                if (w <= 1e-9) continue;
                const double x = (m[0] * c[0] + m[4] * c[1] + m[8] * c[2] + m[12]) / w;
                const double y = (m[1] * c[0] + m[5] * c[1] + m[9] * c[2] + m[13]) / w;
                if (PointInPoly(x, y, op.poly)) out.push_back(f);
            }
        }
        return Kill(out);
    }

    size_t Islands(int minFaces) {
        std::vector<uint32_t> parent(nv_);
        std::iota(parent.begin(), parent.end(), 0u);
        auto find = [&](uint32_t x) {
            while (parent[x] != x) parent[x] = parent[parent[x]], x = parent[x];
            return x;
        };
        auto unite = [&](uint32_t a, uint32_t b) {
            a = find(a), b = find(b);
            if (a != b) (a < b ? parent[b] : parent[a]) = std::min(a, b);
        };
        for (size_t f = 0; f < nf_; ++f)
            if (alive_[f]) unite(idx_[f * 3], idx_[f * 3 + 1]), unite(idx_[f * 3], idx_[f * 3 + 2]);
        std::vector<uint32_t> count(nv_, 0);
        for (size_t f = 0; f < nf_; ++f)
            if (alive_[f]) count[find(idx_[f * 3])]++;
        std::vector<size_t> out;
        for (size_t f = 0; f < nf_; ++f)
            if (alive_[f] && count[find(idx_[f * 3])] < static_cast<uint32_t>(minFaces)) out.push_back(f);
        return Kill(out);
    }

    struct Loop {
        std::vector<uint32_t> verts;
        double len = 0;
    };

    // 경계 고리 (sculpt.js boundaryLoops와 같음)
    std::vector<Loop> BoundaryLoops() const {
        auto hasEdge = [&](uint32_t a, uint32_t b) {
            for (uint32_t k = vfStart_[a]; k < vfStart_[a + 1]; ++k) {
                const uint32_t fi = vfList_[k];
                if (!alive_[fi]) continue;
                const size_t f = static_cast<size_t>(fi) * 3;
                for (int j = 0; j < 3; ++j)
                    if (idx_[f + j] == a && idx_[f + (j + 1) % 3] == b) return true;
            }
            return false;
        };
        std::vector<uint32_t> from, to;
        for (size_t f = 0; f < nf_; ++f) {
            if (!alive_[f]) continue;
            for (int j = 0; j < 3; ++j) {
                const uint32_t a = idx_[f * 3 + j], b = idx_[f * 3 + (j + 1) % 3];
                if (a != b && !hasEdge(b, a)) from.push_back(a), to.push_back(b);
            }
        }
        std::unordered_map<uint32_t, std::vector<uint32_t>> out;
        for (uint32_t e = 0; e < from.size(); ++e) out[from[e]].push_back(e);
        std::vector<uint8_t> used(from.size(), 0);
        std::vector<Loop> loops;
        for (uint32_t e0 = 0; e0 < from.size(); ++e0) {
            if (used[e0]) continue;
            Loop L;
            int64_t e = e0;
            bool closed = false;
            while (e >= 0 && !used[static_cast<size_t>(e)]) {
                used[static_cast<size_t>(e)] = 1;
                L.verts.push_back(from[static_cast<size_t>(e)]);
                if (to[static_cast<size_t>(e)] == from[e0]) { closed = true; break; }
                int64_t nextE = -1;
                const auto it = out.find(to[static_cast<size_t>(e)]);
                if (it != out.end())
                    for (uint32_t x : it->second)
                        if (!used[x]) { nextE = x; break; }
                e = nextE;
            }
            if (!closed || L.verts.size() < 3) continue;
            for (size_t i = 0; i < L.verts.size(); ++i) L.len += Dist3(Pos(L.verts[i]), Pos(L.verts[(i + 1) % L.verts.size()]));
            loops.push_back(std::move(L));
        }
        return loops;
    }

    // 점마다 가장 가까운 경계 정점의 고리 (같은 고리는 한 번, 처음 고른 순서대로)
    size_t FillAt(const std::vector<std::array<double, 3>>& ps) {
        const auto loops = BoundaryLoops();
        std::vector<Loop> pick;
        std::vector<const Loop*> seen;
        for (const auto& p : ps) {
            const Loop* best = nullptr;
            double bd = INFINITY;
            for (const auto& L : loops)
                for (uint32_t v : L.verts) {
                    const double d = (Get(v, 0) - p[0]) * (Get(v, 0) - p[0]) + (Get(v, 1) - p[1]) * (Get(v, 1) - p[1]) + (Get(v, 2) - p[2]) * (Get(v, 2) - p[2]);
                    if (d < bd) bd = d, best = &L;
                }
            if (best && std::find(seen.begin(), seen.end(), best) == seen.end()) seen.push_back(best), pick.push_back(*best);
        }
        return pick.empty() ? 0 : Fill(pick);
    }

    size_t FillAll(double max) {
        std::vector<Loop> sel;
        for (auto& L : BoundaryLoops())
            if (L.len <= max) sel.push_back(std::move(L));
        return sel.empty() ? 0 : Fill(sel);
    }

    // 고리들을 메운다 (sculpt.js #fill과 같은 규칙): 테두리에서 가운데로 줄어드는 동심 고리를 이웃끼리 꿰맨다
    size_t Fill(const std::vector<Loop>& loops) {
        std::vector<V3> newPos, newCol;
        std::vector<std::array<uint32_t, 3>> newTris;
        uint32_t next = static_cast<uint32_t>(nv_);
        auto posOf = [&](uint32_t v) { return v < nv_ ? Pos(v) : newPos[v - nv_]; };
        auto colOf = [&](uint32_t v) {
            return v < nv_ ? V3{double(col_[v * 3]), double(col_[v * 3 + 1]), double(col_[v * 3 + 2])} : newCol[v - nv_];
        };
        for (const auto& Lp : loops) {
            const std::vector<uint32_t> R(Lp.verts.rbegin(), Lp.verts.rend());
            const size_t n = R.size();
            if (n > kFillMaxRim) continue;
            if (n == 3) {
                newTris.push_back({R[0], R[1], R[2]});
                continue;
            }
            std::vector<V3> BP(n), BC(n);
            V3 C{}, bc{}, N{};
            for (size_t i = 0; i < n; ++i) BP[i] = posOf(R[i]), BC[i] = colOf(R[i]);
            for (size_t i = 0; i < n; ++i) {
                const V3 &p = BP[i], &q = BP[(i + 1) % n];
                N[0] += (p[1] - q[1]) * (p[2] + q[2]), N[1] += (p[2] - q[2]) * (p[0] + q[0]), N[2] += (p[0] - q[0]) * (p[1] + q[1]);
                for (int a = 0; a < 3; ++a) C[a] += BP[i][a] / n, bc[a] += BC[i][a] / n;
            }
            std::vector<double> s(n + 1, 0.0);
            for (size_t i = 0; i < n; ++i) s[i + 1] = s[i] + Dist3(BP[i], BP[(i + 1) % n]);
            const double total = s[n] > 0 ? s[n] : 1e-12;
            for (auto& x : s) x /= total;
            double rAvg = 0;
            for (size_t i = 0; i < n; ++i) rAvg += Dist3(BP[i], C) / n;
            const double area = std::max(std::sqrt(N[0] * N[0] + N[1] * N[1] + N[2] * N[2]) / 2, 3.14159265358979 * rAvg * rAvg * 0.25);
            const double h = std::max({total / n, std::sqrt(area / (0.866 * kFillBudget)), 1e-12});
            const int K = std::clamp(static_cast<int>(std::lround(rAvg / h)), 1, 400);
            const long nb0 = std::clamp(std::lround(total / h), 3L, static_cast<long>(n));
            auto sample = [&](double t, V3& p, V3& c) {
                size_t i = 0;
                while (i < n - 1 && s[i + 1] <= t) ++i;
                const double f = s[i + 1] > s[i] ? (t - s[i]) / (s[i + 1] - s[i]) : 0;
                const size_t j = (i + 1) % n;
                for (int a = 0; a < 3; ++a) p[a] = BP[i][a] + (BP[j][a] - BP[i][a]) * f, c[a] = BC[i][a] + (BC[j][a] - BC[i][a]) * f;
            };
            std::vector<std::array<uint32_t, 3>> tris;
            auto stitch = [&](const std::vector<uint32_t>& A, const std::vector<double>& sA, const std::vector<uint32_t>& B, const std::vector<double>& sB) {
                size_t i = 0, j = 0;
                const size_t nA = A.size(), nB = B.size();
                while (i < nA || j < nB) {
                    const double na = i < nA ? (i + 1 < nA ? sA[i + 1] : 1.0) : INFINITY;
                    const double nb = j < nB ? (j + 1 < nB ? sB[j + 1] : 1.0) : INFINITY;
                    if (na <= nb) tris.push_back({A[i], A[(i + 1) % nA], B[j % nB]}), ++i;
                    else tris.push_back({A[i % nA], B[(j + 1) % nB], B[j % nB]}), ++j;
                }
            };
            std::vector<uint32_t> A = R;
            std::vector<double> sA(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
            for (int k = 1; k < K; ++k) {
                const long m = std::lround(nb0 * (1.0 - static_cast<double>(k) / K));
                if (m < 3) break;
                const double t = static_cast<double>(k) / K;
                std::vector<uint32_t> B;
                std::vector<double> sB;
                for (long j = 0; j < m; ++j) {
                    V3 p, c;
                    sample(static_cast<double>(j) / m, p, c);
                    B.push_back(next++);
                    sB.push_back(static_cast<double>(j) / m);
                    V3 q, cc;
                    for (int a = 0; a < 3; ++a) q[a] = C[a] + (p[a] - C[a]) * (1 - t), cc[a] = c[a] * (1 - t) + bc[a] * t;
                    newPos.push_back(q);
                    newCol.push_back(cc);
                }
                stitch(A, sA, B, sB);
                A = std::move(B);
                sA = std::move(sB);
            }
            const uint32_t cv = next++;
            newPos.push_back(C);
            newCol.push_back(bc);
            for (size_t i = 0; i < A.size(); ++i) tris.push_back({A[i], A[(i + 1) % A.size()], cv});
            // 새 정점: 이웃 평균으로 막처럼 편다 (색도 함께)
            std::map<uint32_t, std::vector<uint32_t>> nb;
            for (const auto& tr : tris)
                for (int j = 0; j < 3; ++j)
                    if (tr[j] >= nv_) nb[tr[j]].push_back(tr[(j + 1) % 3]), nb[tr[j]].push_back(tr[(j + 2) % 3]);
            for (int it = 0; it < 100; ++it) {
                std::vector<std::pair<V3, V3>> upd;
                upd.reserve(nb.size());
                for (const auto& [v, l] : nb) {
                    V3 p{}, c{};
                    for (uint32_t u : l) {
                        const V3 q = posOf(u), cc = colOf(u);
                        for (int a = 0; a < 3; ++a) p[a] += q[a] / l.size(), c[a] += cc[a] / l.size();
                    }
                    upd.push_back({p, c});
                }
                size_t i = 0;
                for (const auto& [v, l] : nb) newPos[v - nv_] = upd[i].first, newCol[v - nv_] = upd[i].second, ++i;
            }
            newTris.insert(newTris.end(), tris.begin(), tris.end());
        }
        if (newTris.empty()) return 0;
        Grow(newPos, newCol, newTris);
        return newTris.size();
    }

    void Grow(const std::vector<V3>& newPos, const std::vector<V3>& newCol, const std::vector<std::array<uint32_t, 3>>& newTris) {
        for (size_t i = 0; i < newPos.size(); ++i) {
            for (int a = 0; a < 3; ++a) {
                P_.push_back(static_cast<float>(newPos[i][a]));
                orig_.push_back(static_cast<float>(newPos[i][a]));
                col_.push_back(static_cast<uint8_t>(std::clamp(std::lround(newCol[i][a]), 0L, 255L)));
            }
        }
        for (const auto& t : newTris) {
            idx_.insert(idx_.end(), t.begin(), t.end());
            alive_.push_back(1);
            sel_.push_back(0);
        }
        nv_ += newPos.size();
        nf_ += newTris.size();
        BuildTopo();
        BuildGrid();
    }

    void Touched(const std::vector<uint32_t>& vs) {
        for (uint32_t v : vs) {
            const double dx = Get(v, 0) - orig_[v * 3], dy = Get(v, 1) - orig_[v * 3 + 1], dz = Get(v, 2) - orig_[v * 3 + 2];
            maxMove_ = std::max(maxMove_, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
    }

    size_t nv_, nf_;
    std::vector<float> P_, orig_;
    std::vector<uint8_t> col_, alive_, sel_;
    std::vector<uint32_t> idx_, vfStart_, vfList_, gStart_, gIds_;
    double lo_[3]{}, cell_ = 1, maxMove_ = 0;
    int dim_[3]{1, 1, 1};
};

}  // namespace

// 다듬은 기록. 찍은 자리를 다시 계산해 좌표가 달라졌으면 내용 대신 개수만 알린다 (지금 메시에 겹치면 엉뚱한 곳을 자른다)
std::string ReadSplatSculpt(const Project& project) {
    const fs::path dir = project.Dir();
    Json j = ReadJsonOr(dir / "06_splat/sculpt.json", nullptr);
    if (!j.is_object()) j = Json{{"version", 1}, {"base", nullptr}, {"ops", Json::array()}};
    if (!j.contains("ops") || !j["ops"].is_array()) j["ops"] = Json::array();
    if (!j["ops"].empty() && OldCoordinates(dir)) {
        j["old"] = j["ops"].size();
        j["ops"] = Json::array();
    }
    return j.dump();
}

// 기록에 바탕 메시의 좌표계를 적어 저장한다. 예전 좌표계의 기록이 있으면 _history로 옮겨 남긴다
void SaveSplatSculpt(const Project& project, const std::string& json) {
    Json j = Json::parse(json);
    (void)ParseSculptOps(j);  // 형식 검사 (틀리면 던진다)
    const fs::path dir = project.Dir(), work = dir / "06_splat";
    fs::create_directories(work);
    const Json all = ReadJsonOr(work / "splat.json", nullptr);
    const std::string base = j.contains("base") && j["base"].is_string() ? j["base"].get<std::string>() : std::string();
    j.erase("sfm");
    if (all.is_object() && all.contains("modes") && all["modes"].contains(base) && all["modes"][base].contains("sfm")) j["sfm"] = all["modes"][base]["sfm"];
    if (OldCoordinates(dir)) {  // 손으로 한 일이라 지우지 않고 옆으로 옮겨 둔다
        fs::create_directories(dir / "_history");
        fs::rename(work / "sculpt.json", history::Unique(dir / "_history/sculpt.json"));
    }
    history::Save(work / "sculpt.json", j.dump(0));
}

// ---------- SpirulaRun.h ----------
namespace spirula {

void Train(const fs::path& exe, const std::wstring& args, const fs::path& work, Progress& progress) {
    const std::wstring all = L"train " + args + kTrainCommon;
    Log::Info("[Spirula] " + WideToUtf8(all));
    progress.Report("train", 0, "학습 데이터 준비 중", true);
    std::string lastErr;
    if (const DWORD code = TrainSpirula(exe, all, work, progress, lastErr); code != 0)
        throw std::runtime_error(std::format("Spirula 학습 실패 (종료 코드 {}){}", code, lastErr.empty() ? "" : ": " + lastErr));
}

void Normals(const fs::path& exe, const fs::path& dataset, const fs::path& model, size_t images, Progress& progress) {
    progress.Report("normals", 0, "표면의 방향 어림할 준비", true);
    const std::regex step(R"(^(\d+) / (\d+) images)");
    std::string lastErr;
    const DWORD code = RunChildProcess(exe, L"geometry " + Quote(dataset) + L" --model " + Quote(model) + L" --lang en", dataset, [&](const std::string& line) {
        std::smatch m;
        if (std::regex_search(line, m, step)) progress.Report("normals", std::stod(m[1].str()) / std::max(1.0, std::stod(m[2].str())), "사진마다 표면의 방향을 어림하는 중");
        else if (line.find("rror") != std::string::npos) lastErr = line;
    }, progress);
    if (code != 0 || CountFiles(dataset / "normals", L".png") != images)
        throw std::runtime_error(std::format("MoGe-2 법선 만들기 실패 (종료 코드 {}){}", code, lastErr.empty() ? "" : ": " + lastErr));
}

void Mesh(const fs::path& exe, const fs::path& run, const fs::path& work, Progress& progress) {
    MeshFromSplats(exe, Quote(run), run / (run.filename().string() + ".ply"), run, work, progress);
    progress.Report("export", 0.1, "메시 읽는 중", true);
    colmap::PlyMesh mesh = colmap::ReadPlyMesh(run / "mesh.ply").mesh;
    const size_t faces = mesh.faces.size();
    if (faces == 0) throw std::runtime_error("메시에 삼각형이 없음");
    if (faces > kViewerFaces) {
        colmap::mvs::MeshSimplificationOptions so;
        so.target_face_ratio = static_cast<double>(kViewerFaces) / static_cast<double>(faces);
        RunBlocking([&] { mesh = colmap::mvs::SimplifyMesh(mesh, so); }, progress, "export",
                    std::format("미리보기용 메시만 경량화 ({}만 → {}만 삼각형 · 원본 유지)", faces / 10000, kViewerFaces / 10000));
    }
    WriteMeshView(run / "mesh_view.bin", mesh);
}

void Edit(colmap::PlyMesh& mesh, const Json& record, Progress& progress) {
    const std::vector<SculptOp> ops = ParseSculptOps(record);
    MeshSculptor sculptor(mesh);
    for (const SculptOp& op : ops) {
        progress.ThrowIfCancelled();
        sculptor.Apply(op);
    }
    sculptor.Export(mesh);
}

void WriteMesh(const fs::path& ply, const colmap::PlyMesh& mesh) { WriteColorPlyMesh(ply, mesh); }
void WriteView(const fs::path& bin, const colmap::PlyMesh& mesh) { WriteMeshView(bin, mesh); }
void Record(const fs::path& work, const std::string& run, const Json& summary) { SaveSummary(work, run, summary); }

}  // namespace spirula

}  // namespace scan360
