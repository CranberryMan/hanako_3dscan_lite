#include "scan360/GpuMemory.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <format>

namespace scan360 {

namespace {

// 화면 확인용 환경 변수의 값. 없으면 -1
double Pretend(const char* name) {
    char* text = nullptr;
    size_t length = 0;
    const double value = _dupenv_s(&text, &length, name) == 0 && text ? std::atof(text) : -1;
    std::free(text);
    return value;
}

}  // namespace

std::optional<GpuMemory> QueryGpuMemory() {
    // nvml.dll은 NVIDIA 드라이버가 System32에 함께 깐다. 헤더 없이 쓰는 함수만 부른다
    struct Memory { unsigned long long total, free, used; };
    const HMODULE dll = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return std::nullopt;
    std::optional<GpuMemory> best;
    const auto init = reinterpret_cast<int (*)()>(GetProcAddress(dll, "nvmlInit_v2"));
    const auto shutdown = reinterpret_cast<int (*)()>(GetProcAddress(dll, "nvmlShutdown"));
    const auto count = reinterpret_cast<int (*)(unsigned*)>(GetProcAddress(dll, "nvmlDeviceGetCount_v2"));
    const auto handle = reinterpret_cast<int (*)(unsigned, void**)>(GetProcAddress(dll, "nvmlDeviceGetHandleByIndex_v2"));
    const auto memory = reinterpret_cast<int (*)(void*, Memory*)>(GetProcAddress(dll, "nvmlDeviceGetMemoryInfo"));
    const auto version = reinterpret_cast<int (*)(int*)>(GetProcAddress(dll, "nvmlSystemGetCudaDriverVersion_v2"));
    const auto name = reinterpret_cast<int (*)(void*, char*, unsigned)>(GetProcAddress(dll, "nvmlDeviceGetName"));
    const auto driver = reinterpret_cast<int (*)(char*, unsigned)>(GetProcAddress(dll, "nvmlSystemGetDriverVersion"));
    if (init && shutdown && count && handle && memory && init() == 0) {
        unsigned n = 0;
        int cuda = 0;
        if (count(&n) != 0) n = 0;
        if (!version || version(&cuda) != 0) cuda = 0;
        for (unsigned i = 0; i < n; ++i) {
            void* device = nullptr;
            Memory m{};
            if (handle(i, &device) != 0 || memory(device, &m) != 0) continue;
            constexpr double kGiB = 1ull << 30;
            GpuMemory g{m.used / kGiB, m.total / kGiB, cuda};
            char text[128]{};
            if (name && name(device, text, sizeof(text)) == 0) g.name = text;
            if (driver && driver(text, sizeof(text)) == 0) g.driver = text;
            if (!best || g.totalGb > best->totalGb) best = g;
        }
        shutdown();
    }
    FreeLibrary(dll);
    if (best) {
        if (const double cuda = Pretend("SCAN360_CUDA"); cuda > 0) best->cuda = static_cast<int>(cuda);
        const double small = Pretend("SCAN360_GPU_GB");
        if (small == 0) return std::nullopt;
        if (small > 0 && small < best->totalGb) best->usedGb = std::max(0.0, best->usedGb - (best->totalGb - small)), best->totalGb = small;
    }
    return best;
}

std::string GpuProblem() {
    const auto gpu = QueryGpuMemory();
    if (!gpu)
        return "NVIDIA 그래픽카드를 찾지 못했습니다. 3D를 만드는 계산에는 NVIDIA RTX 그래픽카드가 필요합니다. "
               "카드가 있다면 NVIDIA 드라이버를 설치하고 PC를 다시 켜 주세요.";
    if (gpu->cuda && gpu->cuda < 13000)
        return std::format("그래픽 드라이버가 오래되었습니다 (CUDA {}.{}까지 지원). NVIDIA 드라이버를 최신으로 바꾸고 PC를 다시 켜 주세요.", gpu->cuda / 1000,
                           gpu->cuda % 1000 / 10);
    return {};
}

}  // namespace scan360
