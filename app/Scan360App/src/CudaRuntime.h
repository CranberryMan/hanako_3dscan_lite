#pragma once

#include <filesystem>
#include <string>

// CUDA 런타임 DLL 찾기
//
// COLMAP이 쓰는 ceres.dll은 CUDA 13의 cublas64_13 / cusolver64_12 / cusparse64_12 DLL을 필요로 한다.
// 이 DLL들은 CUDA Toolkit 폴더(bin\x64)에 있고 설치 프로그램이 시스템 PATH에 넣어 주지만,
// CUDA 설치 전에 켜진 탐색기·셸·VS에서 앱을 띄우면 그 PATH가 반영되지 않아 실행 자체가 실패한다.
// 그래서 ceres DLL은 지연 로드(/DELAYLOAD)하고, 앱 시작 때 CUDA 폴더를 직접 찾아 이 프로세스의 PATH 앞에 붙인다.
namespace scan360::app::CudaRuntime {

// 시작 시 한 번 호출: CUDA 13 bin 폴더를 찾아 프로세스 PATH 앞에 추가한다. 찾은 폴더(없으면 빈 경로)를 돌려준다.
std::filesystem::path Prepare();

// 물체를 만들기 직전 확인: ceres DLL(과 CUDA DLL)을 실제로 불러올 수 있는지. 문제 없으면 빈 문자열, 아니면 사용자용 한국어 안내.
std::string CheckAvailable();

}  // namespace scan360::app::CudaRuntime
