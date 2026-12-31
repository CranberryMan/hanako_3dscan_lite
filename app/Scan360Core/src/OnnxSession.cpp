#include "OnnxSession.h"

#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <dml_provider_factory.h>

#pragma comment(lib, "dxgi.lib")

namespace scan360 {

namespace {

// 전용 메모리가 가장 큰 GPU (노트북처럼 0번이 내장 GPU인 경우 대비). DirectML 장치 번호 = DXGI 어댑터 번호
int PickAdapter(std::string& name) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 0;
    int best = 0;
    SIZE_T bestMem = 0;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.DedicatedVideoMemory > bestMem) {
            bestMem = d.DedicatedVideoMemory;
            best = static_cast<int>(i);
            name = WideToUtf8(d.Description);
        }
        a.Reset();
    }
    return best;
}

}  // namespace

Ort::Session OpenOnnx(const std::filesystem::path& model, std::string& device, bool cpu) {
    static Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "HanakoLite");
    Ort::SessionOptions so;
    so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    // DirectML 요구사항: 메모리 패턴 끄기, 순차 실행
    so.DisableMemPattern();
    so.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
    if (cpu) {
        device = "CPU";
    } else if (OrtStatus* st = OrtSessionOptionsAppendExecutionProvider_DML(so, PickAdapter(device))) {
        const std::string msg = Ort::GetApi().GetErrorMessage(st);
        Ort::GetApi().ReleaseStatus(st);
        Log::Warn("[AI] DirectML을 쓸 수 없어 CPU로 계산한다 (느림): " + msg);
        device = "CPU";
    }
    return Ort::Session(env, model.c_str(), so);
}

}  // namespace scan360
