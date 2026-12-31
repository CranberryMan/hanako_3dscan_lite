#pragma once
// 폰·카메라 사진 파일 하나를 읽는다: 한글 경로, 회전 정보, 색 공간(Display P3 등 → sRGB), 35mm 환산 초점거리, 카메라 이름.
// HEIC는 FFmpeg로 연다. Windows에 'HEVC 비디오 확장'이 없는 PC에서도 열리고, 어느 PC에서나 결과가 같다.
// 그 밖의 형식(JPG, PNG, TIFF, WebP)은 Windows(WIC)로 연다.

#include <opencv2/core.hpp>

#include <filesystem>
#include <string>

namespace scan360 {

struct PhotoFile {
    cv::Mat bgr;         // sRGB, 바로 세운 그림
    double focal35 = 0;  // 35mm 환산 초점거리 (0 = 기록 없음)
    std::string camera;
};

enum class PhotoReader { Auto, FFmpeg, Windows };  // Auto가 아닌 것은 둘을 견주는 시험용

// 읽을 수 없으면 std::runtime_error (사용자에게 보여 줄 말)
PhotoFile LoadPhoto(const std::filesystem::path& file, PhotoReader reader = PhotoReader::Auto);

}  // namespace scan360
