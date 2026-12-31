#include "CudaRuntime.h"

#include "AppPaths.h"

#include <windows.h>
#include <shlobj.h>

#include "scan360/GpuMemory.h"
#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <algorithm>
#include <format>
#include <vector>

namespace fs = std::filesystem;

namespace scan360::app::CudaRuntime {
namespace {

// 확인용 대표 DLL (CUDA 13 전용 이름)
constexpr const wchar_t* kProbeDll = L"cublas64_13.dll";

constexpr const wchar_t* kCeresDll = L"ceres.dll";

fs::path g_cudaBin;

// 레지스트리의 시스템 환경 변수 (이 프로세스가 물려받은 값이 오래됐어도 최신 값을 읽는다)
std::wstring MachineEnv(const wchar_t* name) {
    wchar_t buf[2048];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", name,
                     RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buf, &size) != ERROR_SUCCESS)
        return {};
    return buf;
}

std::wstring ProcessEnv(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring v(n, L'\0');
    v.resize(GetEnvironmentVariableW(name, v.data(), n));
    return v;
}

// CUDA 루트 폴더 후보 → DLL이 실제로 있는 bin 폴더
fs::path FindBin(const fs::path& root) {
    if (root.empty()) return {};
    std::error_code ec;
    for (const auto& bin : {root / L"bin" / L"x64", root / L"bin"})  // CUDA 13은 bin\x64, 예전 버전은 bin
        if (fs::exists(bin / kProbeDll, ec)) return bin;
    return {};
}

fs::path Locate() {
    const fs::path ours = AppPaths::ExeDir().parent_path() / L"cuda";  // 나눠 주는 판은 CUDA 파일을 함께 넣는다
    if (std::error_code ec; fs::exists(ours / kProbeDll, ec)) return ours;
    std::vector<fs::path> roots;
    roots.emplace_back(MachineEnv(L"CUDA_PATH"));
    roots.emplace_back(ProcessEnv(L"CUDA_PATH"));

    // 기본 설치 위치의 v13.x 폴더들 (새 버전 먼저)
    PWSTR pf = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &pf))) {
        const fs::path base = fs::path(pf) / L"NVIDIA GPU Computing Toolkit" / L"CUDA";
        std::vector<fs::path> versions;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(base, ec))
            if (e.is_directory() && e.path().filename().wstring().starts_with(L"v13")) versions.push_back(e.path());
        std::sort(versions.rbegin(), versions.rend());
        roots.insert(roots.end(), versions.begin(), versions.end());
    }
    CoTaskMemFree(pf);

    for (const auto& r : roots)
        if (auto bin = FindBin(r); !bin.empty()) return bin;
    return {};
}

}  // namespace

fs::path Prepare() {
    g_cudaBin = Locate();
    if (g_cudaBin.empty()) {
        Log::Warn("CUDA 13 파일(cublas64_13.dll)이 없어 3D를 만드는 계산을 할 수 없음");
        return {};
    }
    // 지연 로드되는 ceres DLL의 의존 DLL(cublas 등)은 표준 검색 순서로 찾으므로 PATH 앞에 붙인다.
    const std::wstring path = g_cudaBin.wstring() + L";" + ProcessEnv(L"PATH");
    SetEnvironmentVariableW(L"PATH", path.c_str());
    Log::Info("CUDA DLL 폴더: " + WideToUtf8(g_cudaBin.wstring()));
    return g_cudaBin;
}

std::string CheckAvailable() {
    if (const auto problem = GpuProblem(); !problem.empty()) return problem;
    // 이미 불러왔으면 그대로 성공. 아니면 지금 불러 본다 (실패해도 앱은 계속 동작).
    if (GetModuleHandleW(kCeresDll) || LoadLibraryW(kCeresDll)) return {};
    const DWORD err = GetLastError();
    Log::Error(std::format("{} 로드 실패 (오류 {}), CUDA 폴더: {}", WideToUtf8(kCeresDll), err,
                           g_cudaBin.empty() ? "없음" : WideToUtf8(g_cudaBin.wstring())));
    if (g_cudaBin.empty())
        return "3D를 만드는 계산에 필요한 CUDA 13 파일(cublas64_13.dll 등)이 없습니다. "
               "프로그램 묶음을 통째로 새로 받거나, CUDA 13을 설치한 뒤 다시 켜 주세요.";
    return std::format("3D를 만드는 계산에 필요한 DLL을 불러오지 못했습니다 (Windows 오류 {}). "
                       "CUDA 폴더({})와 앱 폴더의 DLL을 확인해 주세요.",
                       err, WideToUtf8(g_cudaBin.wstring()));
}

}  // namespace scan360::app::CudaRuntime
