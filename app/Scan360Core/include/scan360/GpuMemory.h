#pragma once
// 그래픽카드(NVIDIA) 살피기. CUDA를 켜지 않고 드라이버(nvml.dll)에 물어보므로 가볍다.
// 그래픽 메모리를 넘기면 멈추지는 않지만, Windows가 PC 메모리를 빌려 수십 배 느려진다. 그래서 시작하기 전에 살핀다.

#include <optional>
#include <string>

namespace scan360 {

struct GpuMemory {
    double usedGb = 0;  // 모든 프로그램이 쓰는 양
    double totalGb = 0;
    int cuda = 0;       // 드라이버가 할 수 있는 CUDA 판 (13.0이면 13000, 0 = 알 수 없음)
    std::string name, driver;  // 카드 이름과 드라이버 판
};
// 메모리가 가장 큰 GPU. 드라이버가 없으면 빈 값.
// 화면 확인용 환경 변수: SCAN360_GPU_GB=8이면 8GB 카드처럼 답한다 (나머지는 다른 프로그램이 차지하고 있다고 본다).
// 0이면 카드가 없는 것처럼, SCAN360_CUDA=12080이면 CUDA 12.8까지만 되는 오래된 드라이버처럼 답한다
std::optional<GpuMemory> QueryGpuMemory();

// 이 PC에서 3D를 만드는 계산(CUDA)을 할 수 없는 까닭. 문제가 없으면 빈 문자열
std::string GpuProblem();

}  // namespace scan360
