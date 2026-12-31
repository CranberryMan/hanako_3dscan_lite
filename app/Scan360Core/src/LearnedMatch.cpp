#include "LearnedMatch.h"

#include "OnnxSession.h"
#include "scan360/StringUtil.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <numeric>
#include <optional>
#include <stdexcept>

namespace scan360 {

namespace fs = std::filesystem;

std::string MatchModels::Missing() const {
    std::string out;
    for (const auto& file : {aliked, lightglue})
        if (std::error_code ec; !fs::exists(file, ec)) out += (out.empty() ? "" : ", ") + WideToUtf8(file.filename().wstring());
    return out;
}

LearnedFeatures LearnedFeatures::Strongest(size_t count) const {
    LearnedFeatures out{width, height, {}, {}, dim};
    count = std::min(count, xy.size());
    out.xy.assign(xy.begin(), xy.begin() + count);
    out.descriptors.assign(descriptors.begin(), descriptors.begin() + count * dim);
    return out;
}

struct LearnedMatcher::Impl {
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::string device;
    std::optional<Ort::Session> extractor, matcher;

    template <typename T, size_t N>
    Ort::Value Tensor(T* data, size_t count, const std::array<int64_t, N>& shape) {
        return Ort::Value::CreateTensor<T>(memory, data, count, shape.data(), shape.size());
    }
};

LearnedMatcher::LearnedMatcher(const MatchModels& models) : impl_(std::make_unique<Impl>()) {
    if (const auto missing = models.Missing(); !missing.empty()) throw std::runtime_error("필요한 파일이 없습니다. 프로그램 묶음을 통째로 새로 받아 주세요. 없는 파일: " + missing);
    impl_->extractor.emplace(OpenOnnx(models.aliked, impl_->device, true));  // DirectML로 돌리면 프로그램이 통째로 꺼진다 (1.24.4)
    impl_->matcher.emplace(OpenOnnx(models.lightglue, impl_->device));
}

LearnedMatcher::~LearnedMatcher() = default;

const std::string& LearnedMatcher::Device() const { return impl_->device; }

LearnedFeatures LearnedMatcher::Extract(const cv::Mat& bgr, int most) {
    // 가로세로가 32의 배수여야 한다. 모자란 만큼 가장자리 색을 이어 붙인다
    const int W = (bgr.cols + 31) / 32 * 32, H = (bgr.rows + 31) / 32 * 32;
    cv::Mat wide;
    cv::copyMakeBorder(bgr, wide, 0, H - bgr.rows, 0, W - bgr.cols, cv::BORDER_REPLICATE);
    const size_t plane = static_cast<size_t>(W) * H;
    std::vector<float> input(plane * 3);
    for (int y = 0; y < H; ++y) {
        const auto* row = wide.ptr<cv::Vec3b>(y);
        for (int x = 0; x < W; ++x)
            for (int c = 0; c < 3; ++c) input[c * plane + static_cast<size_t>(y) * W + x] = row[x][2 - c] / 255.0f;
    }
    int64_t count = most;
    float least = 0.05f;  // 무늬가 적은 물체에서도 모자라지 않게 COLMAP의 기본값(0.2)보다 낮게
    const Ort::Value in[] = {impl_->Tensor(input.data(), input.size(), std::array<int64_t, 4>{1, 3, H, W}),
                             impl_->Tensor(&count, 1, std::array<int64_t, 0>{}), impl_->Tensor(&least, 1, std::array<int64_t, 0>{})};
    const char* inNames[] = {"image", "max_keypoints", "min_score"};
    const char* outNames[] = {"keypoints", "descriptors", "scores"};
    const auto out = impl_->extractor->Run(Ort::RunOptions{nullptr}, inNames, in, 3, outNames, 3);

    const auto shape = out[1].GetTensorTypeAndShapeInfo().GetShape();  // [1, 특징점, 128]
    const float* xy = out[0].GetTensorData<float>();                   // -1 ~ 1, 첫 픽셀의 한가운데가 -1
    const float* descriptors = out[1].GetTensorData<float>();
    const float* scores = out[2].GetTensorData<float>();
    LearnedFeatures f;
    f.width = bgr.cols, f.height = bgr.rows, f.dim = static_cast<int>(shape.at(2));
    std::vector<int64_t> order(shape.at(1));
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int64_t a, int64_t b) { return scores[a] > scores[b]; });
    for (const int64_t i : order) {
        const float x = (xy[2 * i] + 1) * 0.5f * (W - 1) + 0.5f, y = (xy[2 * i + 1] + 1) * 0.5f * (H - 1) + 0.5f;
        if (scores[i] < least || !(x >= 0 && y >= 0 && x < f.width && y < f.height)) continue;
        f.xy.emplace_back(x, y);
        f.descriptors.insert(f.descriptors.end(), descriptors + i * f.dim, descriptors + (i + 1) * f.dim);
    }
    // DirectML은 입력 크기가 바뀔 때마다 준비를 다시 한다. 특징점 수를 256의 배수로 맞춰 크기의 종류를 줄인다
    if (const size_t keep = f.xy.size() / 256 * 256; keep) f.xy.resize(keep), f.descriptors.resize(keep * f.dim);
    return f;
}

std::vector<std::pair<int, int>> LearnedMatcher::Match(const LearnedFeatures& a, const LearnedFeatures& b) {
    std::vector<std::pair<int, int>> pairs;
    if (a.xy.size() < 2 || b.xy.size() < 2) return pairs;
    // LightGlue는 첫 픽셀의 한가운데가 (0, 0)이다
    std::vector<float> at[2], words[2];
    std::array<float, 2> size[2];
    const LearnedFeatures* both[] = {&a, &b};
    for (int k = 0; k < 2; ++k) {
        for (const auto& p : both[k]->xy) at[k].insert(at[k].end(), {p.x - 0.5f, p.y - 0.5f});
        words[k] = both[k]->descriptors;
        size[k] = {static_cast<float>(both[k]->width), static_cast<float>(both[k]->height)};
    }
    const int64_t n[] = {static_cast<int64_t>(a.xy.size()), static_cast<int64_t>(b.xy.size())};
    const Ort::Value in[] = {impl_->Tensor(at[0].data(), at[0].size(), std::array<int64_t, 3>{1, n[0], 2}),
                             impl_->Tensor(at[1].data(), at[1].size(), std::array<int64_t, 3>{1, n[1], 2}),
                             impl_->Tensor(words[0].data(), words[0].size(), std::array<int64_t, 3>{1, n[0], a.dim}),
                             impl_->Tensor(words[1].data(), words[1].size(), std::array<int64_t, 3>{1, n[1], b.dim}),
                             impl_->Tensor(size[0].data(), 2, std::array<int64_t, 2>{1, 2}),
                             impl_->Tensor(size[1].data(), 2, std::array<int64_t, 2>{1, 2})};
    const char* inNames[] = {"kpts0", "kpts1", "desc0", "desc1", "image_size0", "image_size1"};
    const char* outNames[] = {"matches0", "mscores0"};
    const auto out = impl_->matcher->Run(Ort::RunOptions{nullptr}, inNames, in, 6, outNames, 2);
    const int64_t* to = out[0].GetTensorData<int64_t>();
    const float* score = out[1].GetTensorData<float>();
    for (int64_t i = 0; i < n[0]; ++i)
        if (to[i] >= 0 && to[i] < n[1] && score[i] >= 0.1f) pairs.emplace_back(static_cast<int>(i), static_cast<int>(to[i]));
    return pairs;
}

}  // namespace scan360
