#pragma once
// 메시를 다듬을 때 쓰는 가벼운 사진 묶음: 카메라와, ¼로 줄인 03_masks_full
//   0 = 가림, 64 = 물체가 없는 곳 (kNoObject, ObjectMesh.cpp), 255 = 물체
#include "scan360/Progress.h"
#include "scan360/StringUtil.h"
#include "texture_fork.h"

#include <colmap/scene/reconstruction.h>
#include <Eigen/Core>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <execution>
#include <filesystem>
#include <numeric>
#include <vector>

namespace scan360::tex {

inline std::vector<MaskView> LoadMaskViews(const colmap::Reconstruction& rec, const std::filesystem::path& maskDir, Progress& progress) {
    std::vector<MaskView> views;
    std::vector<std::filesystem::path> files;
    for (const auto& [id, image] : rec.Images()) {
        if (!image.HasPose()) continue;
        const auto& cam = rec.Camera(image.CameraId());
        const colmap::Rigid3d pose = image.CamFromWorld();
        Eigen::Matrix<double, 3, 4> Rt;
        Rt << pose.rotation().toRotationMatrix(), pose.translation();
        views.push_back({(cam.CalibrationMatrix() * Rt).cast<float>(), image.ProjectionCenter().cast<float>(), {}});
        files.push_back(maskDir / (Utf8ToWide(image.Name()) + L".png"));
    }
    std::vector<size_t> ids(views.size());
    std::iota(ids.begin(), ids.end(), size_t{0});
    std::for_each(std::execution::par, ids.begin(), ids.end(), [&](size_t i) {
        if (progress.Cancelled()) return;
        const cv::Mat m = ReadImage(files[i], cv::IMREAD_GRAYSCALE);
        if (m.empty()) return;
        cv::resize(m, views[i].mask, {}, 0.25, 0.25, cv::INTER_NEAREST);
        views[i].P.topRows<2>() *= static_cast<float>(views[i].mask.cols) / m.cols;
    });
    progress.ThrowIfCancelled();
    std::erase_if(views, [](const MaskView& v) { return v.mask.empty(); });
    return views;
}

}  // namespace scan360::tex
