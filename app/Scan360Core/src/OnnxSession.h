#pragma once
// ONNX 모델을 그래픽카드(DirectML)로 돌릴 준비 (사진 잇기, LearnedMatch.cpp)

#include <onnxruntime_cxx_api.h>

#include <filesystem>
#include <string>

namespace scan360 {

// 모델을 연다. DirectML을 쓸 수 없으면 CPU로 연다 (느림). device = 쓰는 장치의 이름. cpu면 처음부터 CPU로
Ort::Session OpenOnnx(const std::filesystem::path& model, std::string& device, bool cpu = false);

}  // namespace scan360
