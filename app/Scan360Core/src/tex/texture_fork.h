// 메시 텍스처 입히기: COLMAP 4.2.1 src/colmap/mvs/texture_mapping.{h,cc}(BSD-3)를 복사해 고친 것 (2026-12-15).
// 바꾼 점:
//   1. 마스크: 뷰마다 마스크(255 = 써도 됨)를 받아, 면의 꼭짓점·중심·변 중점이 모두 마스크 안일 때만 그 뷰에서 가져온다.
//   2. 색 일치: 면마다 후보 뷰의 색(작게 줄인 사진에서 표본)을 모아, 가장 많은 뷰가 동의하는 색 무리에서 벗어난 뷰는 뺀다
//      (Waechter 2014의 사진 일치 검사를 단순화). 면에서 본 방향이 12° 안인 후보들은 한 표가 되게 나눠 세고,
//      거리는 √밝기 공간에서 잰다 (문턱 = consistencyThreshold / 20, 중간 회색에서 RGB 약 45와 같다).
//   3. 어느 뷰에서도 깨끗하게 안 보이는 면은 정점 색으로 채운다 (아틀라스 아래쪽의 작은 칸). 색은 둘레의 사진에 맞춘다 (5b).
//   4. 텍스처 크기 상한: 아틀라스가 maxAtlasSize 안에 들도록 배율을 자동으로 정한다.
//   5. 메모리: 사진 전체는 굽는 동안 뷰 하나씩만 읽는다. 선택 단계는 줄인 사진·마스크만 쓴다.
//   6. 색 보정: 이음매 양쪽 색 차이를 아틀라스에서 재고, 같은 구역 안 이웃 꼭짓점끼리 매끄럽게 하는 항을 더했다 (Waechter 전역 색 맞춤).
//   7. 뷰마다 weight(점수 배수): 흐린 사진을 덜 쓴다. 점수는 투영 면적(픽셀)이라 가까이서 찍은 사진이 자연히 앞선다.
//   8. 가림 검사 완화: 꼭짓점 대신 꼭짓점을 중심 쪽으로 15% 들인 점 3개 + 중심 중 3곳 이상 보이면 통과, 0.3% 안쪽 겹침은 가림으로 안 침.
//      뒷면에서만 보이는 면(뒤집혀 나온 면)도 받고 faceFlip으로 알린다.
//   9. 이웃 따라 채우기: 사진을 못 받은 면은 이웃 면이 쓰는 사진에 완화한 조건으로 비춰 보고 보이면 그 사진을 쓴다.
//  10. 이어진 면은 되도록 같은 사진으로 (PhotoCuts.h), 구역 둘레에는 사진을 조금 더 담고, 마지막에 경계의 색을 맞춘다 (MatchBorders.h).
// 본 프로그램의 것에서 방 전용(2048 타일 여러 장, 고화질 사진, 원본 영상, 거울 묶음, 어안 렌즈)을 뺀 것이고, 물체의 결과는 바이트까지 같다.
#pragma once
#include <colmap/util/ply.h>

#include <Eigen/Core>
#include <opencv2/core.hpp>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace scan360::tex {

struct TexView {
    std::string name;
    Eigen::Matrix<float, 3, 4> P;  // 원본 해상도 픽셀 좌표 (COLMAP: 픽셀 모서리가 0)
    Eigen::Vector3f center;        // 카메라 중심 (월드)
    int width = 0, height = 0;
    std::filesystem::path imagePath;
    cv::Mat small;      // 색 표본용 줄인 사진 (BGR 8비트)
    float smallScale = 1;  // small 픽셀 = 원본 픽셀 × smallScale
    cv::Mat mask;       // 255 = 써도 됨 (8비트, 이미 깎아 둔 것). 비어 있으면 전부 사용
    float maskScale = 1;   // mask 픽셀 = 원본 픽셀 × maskScale
    float weight = 1;      // 점수 배수
    // 우대 구역: 255인 곳에 면 중심이 있으면 점수 × preferBonus
    cv::Mat prefer;
    float preferScale = 1, preferBonus = 2;
};

// 메시를 다듬을 때 쓰는 가벼운 사진 (MaskViews.h)
struct MaskView {
    Eigen::Matrix<float, 3, 4> P;  // 줄인 마스크의 픽셀로 보낸다
    Eigen::Vector3f center;
    cv::Mat mask;                  // 0 = 가림, 64 = 물체가 없는 곳, 255 = 물체

    // 점이 비치는 곳의 마스크 값. 화면 밖이면 -1 (앞에 다른 것이 있는지는 보지 않는다)
    int At(const Eigen::Vector3f& x) const {
        const Eigen::Vector3f p = P.leftCols<3>() * x + P.col(3);
        if (p.z() < 0.05f) return -1;
        const float u = p.x() / p.z(), v = p.y() / p.z();
        if (!(u >= 0 && v >= 0 && u < mask.cols && v < mask.rows)) return -1;
        return mask.at<uint8_t>(static_cast<int>(v), static_cast<int>(u));
    }
};

struct RepairStats;
struct TexOptions {
    double minCosNormalAngle = 0.2;      // 면 법선과 보는 방향 사이 cos 하한 (COLMAP 0.1)
    int smoothingIterations = 3;
    int inpaintRadius = 5;
    double colorRegularization = 0.01;   // 0으로 끌어당기는 힘 (작을수록 넓게 보정)
    double colorSmoothness = 1.0;        // 같은 구역 안 이웃 꼭짓점 보정값을 비슷하게
    float consistencyThreshold = 40.0f;  // 색 거리(0~255 RGB) 이 안이면 같은 무리
    double voteAngleDeg = 12.0;          // 색 일치 투표: 면에서 본 방향이 이 각도 안인 사진들은 합쳐서 한 표쯤
    int maxAtlasSize = 4096;             // 아틀라스 가로·세로 상한
    int fallbackCell = 4;                // 정점 색 칸 크기 (픽셀)
    int neighborFillRounds = 8;          // 이웃 따라 채우기 반복 수
    double neighborMinCos = 0.02;
    bool growUnseen = true;              // 사진을 못 입힌 면의 색을 둘레의 사진에 맞춘다 (5b)
};

struct TexStats {
    size_t seamsBefore = 0, seamsAfter = 0;
    double prepareSec = 0, selectSec = 0, smoothSec = 0, atlasSec = 0, colorSec = 0, finishSec = 0, gpuSec = 0;
    size_t gpuBytes = 0, gpuFaces = 0;
    size_t faces = 0, assigned = 0, fallback = 0, regions = 0, flipped = 0, neighborFilled = 0, unseen = 0;
    double candidatesPerFace = 0, rejectedByConsistency = 0;  // 평균 후보 수, 색 일치로 뺀 후보 비율
    double scale = 1;
    int atlasWidth = 0, atlasHeight = 0;
};

struct TexResult {
    cv::Mat atlas;               // BGR 8비트
    std::vector<float> faceUvs;  // 면마다 6개 (u,v)×3, (0,0) = 왼쪽 아래
    std::vector<int> faceView;   // 면마다 뷰 번호, -1 = 정점 색
    std::vector<uint8_t> faceFilled;  // 1 = 이웃 따라 채운 면
    std::vector<uint8_t> faceFlip;  // 1 = 카메라가 뒷면에서만 보는 면 → 저장할 때 꼭짓점 2·3(과 UV)을 바꿔 면 방향을 뒤집는다
    TexStats stats;
};

using TexProgress = std::function<void(const std::string& stage, double fraction, const std::string& msg)>;

// progress는 한 번에 한 스레드에서만 불린다 (안에서 잠금). cancelled()가 참이면 그 자리에서 cancelled 예외를 던지게
// 하려고 throwIfCancelled를 받는다 (호출한 쪽의 취소 예외를 그대로 쓴다).
TexResult TextureMesh(colmap::PlyMesh& mesh, const std::vector<TexView>& views, const TexOptions& options,
                      const TexProgress& progress, const std::function<void()>& throwIfCancelled);

// 다른 것에 가려서만 생긴 구멍을 메운다. 물체가 있거나 없는 것이 찍힌 자리와 바깥 둘레는 그대로 둔다.
RepairStats CloseHiddenGaps(colmap::PlyMesh& mesh, const std::vector<MaskView>& views, const std::function<void()>& throwIfCancelled);

// 사진 파일 읽기 (한글 경로 가능, BGR 8비트). 실패하면 빈 Mat
cv::Mat ReadImage(const std::filesystem::path& p, int flags);

}  // namespace scan360::tex
