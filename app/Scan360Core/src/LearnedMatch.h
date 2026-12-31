#pragma once
// AI로 사진 잇기: 특징점 ALIKED(N16ROT), 짝짓기 LightGlue.
// 물체를 빙 둘러 찍은 사진은 옆 사진과 20도 넘게 벌어져서, 흔히 쓰는 SIFT로는 이어지지 않는다
// (시험 사진 20장: SIFT는 두 덩어리로 끊어지고, 이것은 20장을 모두 이었다).
// 모델을 부르는 방법은 COLMAP 4.2.1의 feature/aliked.cc와 onnx_matchers.cc(BSD-3)를 따른다.

#include <opencv2/core.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace scan360 {

struct MatchModels {
    std::filesystem::path aliked, lightglue;  // aliked-n16rot.onnx, aliked-lightglue.onnx
    std::string Missing() const;              // 없는 파일 (모두 있으면 빈 문자열)
};

struct LearnedFeatures {
    int width = 0, height = 0;
    std::vector<cv::Point2f> xy;     // 왼쪽 위 모서리가 (0, 0) (COLMAP과 같다)
    std::vector<float> descriptors;  // 특징점마다 dim개
    int dim = 0;
    LearnedFeatures Strongest(size_t count) const;  // 앞의 것(점수가 높은 것)만
};

class LearnedMatcher {
public:
    explicit LearnedMatcher(const MatchModels& models);
    ~LearnedMatcher();
    const std::string& Device() const;  // LightGlue를 돌리는 장치

    LearnedFeatures Extract(const cv::Mat& bgr, int most = 2048);  // 점수가 높은 것부터
    std::vector<std::pair<int, int>> Match(const LearnedFeatures& a, const LearnedFeatures& b);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace scan360
