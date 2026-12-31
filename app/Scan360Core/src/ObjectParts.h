#pragma once
// 물체 모드를 나눠 쓴 파일들이 함께 쓰는 것 (Objects.cpp와 Object….cpp). Scan360Core 내부 전용 헤더.

#include "scan360/Objects.h"

#include <Eigen/Core>
#include <Eigen/Geometry>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

#include <colmap/util/ply.h>

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace scan360::objects {

namespace fs = std::filesystem;
using Json = nlohmann::json;

struct Shot {
    std::string id;              // "0001"
    fs::path original, small;    // 가져온 파일, 긴 변 1600으로 줄인 그림
    double focal35 = 0;          // 35mm 환산 초점거리 (0 = 기록 없음)
    std::string camera;
    std::string Name() const { return "photo/" + id + ".jpg"; }  // 02_views와 카메라 모델에서 쓰는 이름
};

int64_t NowMs();
std::string Mark(std::string_view bytes);                  // 같은지 견줄 지문 (FNV-1a)
Json ReadJson(const fs::path& file);                       // 없거나 못 읽으면 null
cv::Mat ReadPicture(const fs::path& file, int flags);      // 못 읽으면 예외
void WritePicture(const fs::path& file, const cv::Mat& image, const std::vector<int>& params = {});
// 새로 만든 폴더를 제자리에 놓는다. 사진에서 언제든 다시 만들 수 있는 것이라 앞의 것은 남기지 않는다
void Replace(const fs::path& made, const fs::path& live);

// 찍은 자리. 02_views와 04_sfm을 새로 쓰고 요약을 돌려준다
Json Align(const Project& project, const std::vector<Shot>& shots, const ObjectTools& tools, Progress& progress);
// 물체 고르기. 03_masks와 01_photos/picked를 새로 쓴다. picks = {"auto", "points"}
Json Pick(const Project& project, const Json& align, const Json& picks, const ObjectTools& tools, Progress& progress);
// 학습한 메시를 사진에 맞춰 다듬는다. mesh를 바꾸고 run에 cameras.json과 photos를 쓴다. 못 하면 던진다
Json Refine(const Project& project, const ObjectTools& tools, const fs::path& run, colmap::PlyMesh& mesh, Progress& progress);
// 깊이 → 학습 → 메시 → 다듬기. 03_masks_full과 06_splat을 새로 쓴다
Json Sculpt(const Project& project, const ObjectTools& tools, Progress& progress);

// 메시에 남은 구멍을 메운다. allowed(새로 만든 면들의 가운데 점)가 거짓이면 그 구멍은 그대로 둔다. 새 면은 mesh.faces의 끝에 붙는다
struct FillStats {
    size_t holes = 0, open = 0, faces = 0;  // 메운 구멍, 둔 구멍, 더한 면
};
using FillRule = std::function<bool(const std::vector<Eigen::Vector3f>&)>;
// rim(구멍 둘레의 점)이 거짓이면 그 둘레는 보지 않는다
FillStats FillHoles(colmap::PlyMesh& mesh, const FillRule& allowed, const FillRule& rim = {});

// 내보낼 물체의 표면
struct Corner {  // 자리와 방향이 같아도 텍스처의 자리가 다르면 따로 둔다
    Eigen::Vector3f at, normal;
    float u = 0, v = 0;
    uint32_t point = 0;  // points의 번호
};
struct Prop {
    std::vector<Eigen::Vector3f> points;  // 텍스처와 상관없이 자리만 센 점. 면이 이어졌는지는 이것으로 본다
    std::vector<Corner> corners;
    std::vector<uint32_t> faces;
    Eigen::AlignedBox3f box;
};
// 물체의 좌표 (Z 위, 앞이 -Y) → 물체 하나를 내보내는 방향 (Y 위, 앞이 +Z인 오른손 좌표)
inline const Eigen::Matrix3d kStanding = (Eigen::Matrix3d() << 1, 0, 0, 0, 0, 1, 0, -1, 0).finished();
// place(물체 좌표의 상자) = 물체의 좌표 → 내보낼 좌표 (미터)
Prop LoadProp(const fs::path& ply, const std::function<Eigen::Affine3d(const Eigen::AlignedBox3d&)>& place);
inline Eigen::Vector3d Foot(const Eigen::AlignedBox3d& box) { return {box.center().x(), box.center().y(), box.min().z()}; }
std::string PropObj(const Prop& prop, const std::string& name);
std::string PropMtl(const std::string& name);
// 다른 형식 (ObjectFormats.cpp). name = 파일 안에 적을 이름, png = 텍스처 파일의 내용. 크기와 위쪽은 형식마다 그 프로그램들이 기대하는 대로 바꾼다
std::string PropGlb(const Prop& prop, const std::string& name, std::string_view png);  // 텍스처까지 파일 하나
std::string PropFbx(const Prop& prop, const std::string& name, std::string_view png);  // 텍스처를 담고, 옆의 <name>.png도 가리킨다
std::string PropStl(const Prop& prop);                                                 // 3D 프린터, 색 없음
std::string Prop3mf(const Prop& prop, const std::string& name, std::string_view png);  // 3D 프린터, 텍스처까지
size_t CountHoles(const Prop& prop);  // 막히지 않은 곳의 수. 3D 프린터는 속이 막힌 모양만 제대로 뽑는다
// Unity는 밉맵이 있는 그림을 가로와 세로가 2의 거듭제곱일 때만 압축한다 (아니면 4배 넘는 그래픽 메모리를 쓴다). 모자란 만큼 오른쪽과 아래에 덧댄다
void PadSheet(Prop& prop, cv::Mat& sheet);

}  // namespace scan360::objects
