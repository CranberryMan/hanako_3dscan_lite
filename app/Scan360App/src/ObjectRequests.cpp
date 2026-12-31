#include "ObjectRequests.h"

#include <algorithm>
#include <stdexcept>
#include <string>

#include "AppPaths.h"
#include "scan360/StringUtil.h"

namespace scan360::app {
namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace request {

ObjectOptions Object(const Json& p) {
    ObjectOptions o;
    o.tools = tools::FindObjectTools();
    o.pickOnly = p.value("pickOnly", false);
    o.renew = p.value("renew", false);
    o.faces = std::clamp(p.value("faces", o.faces), 1'000, 5'000'000);
    return o;
}

ObjectExportOptions ObjectExport(const Json& p) {
    ObjectExportOptions o;
    if (const std::string dest = p.value("dest", std::string()); !dest.empty()) {
        o.dest = Utf8ToWide(dest);
        if (!o.dest.is_absolute()) throw std::runtime_error("내보낼 폴더는 전체 경로여야 함");
    }
    o.name = p.value("name", std::string());
    o.heightCm = p.value("heightCm", 0.0);
    o.formats = p.value("formats", o.formats);
    return o;
}

}  // namespace request

namespace tools {

// 재료가 모여 있는 폴더: 실행 파일 위쪽에서 python\python.exe가 있는 곳. 나눠 주는 묶음과 개발 폴더의 모양이 같다
static fs::path Home() {
    fs::path base = AppPaths::ExeDir();
    for (int i = 0; i < 5 && base.has_relative_path(); ++i, base = base.parent_path())
        if (fs::exists(base / L"python" / L"python.exe")) return base;
    return AppPaths::ExeDir().parent_path();
}

ObjectTools FindObjectTools() {
    const fs::path root = Home(), models = root / L"models", scripts = root / L"tools";
    // 모델은 Hugging Face 캐시 형식(models\hf\hub\models--<조직>--<이름>\snapshots\<해시>)에서 첫 스냅샷을 쓴다
    const auto snapshot = [&](const wchar_t* repo) {
        std::error_code ec;
        const fs::path d = models / L"hf" / L"hub" / repo / L"snapshots";
        for (const auto& e : fs::directory_iterator(d, ec))
            if (e.is_directory(ec)) return e.path();
        return d / L"(없음)";
    };
    ObjectTools t;
    t.aliked = models / L"colmap_onnx" / L"aliked-n16rot.onnx";
    t.lightglue = models / L"colmap_onnx" / L"aliked-lightglue.onnx";
    t.maskScript = scripts / L"object_mask.py";
    t.sam2Dir = root / L"third_party" / L"sam2-main";
    t.sam2Model = models / L"sam2" / L"sam2.1_hiera_large.pt";
    t.ai.python = root / L"python" / L"python.exe";
    t.ai.da3Script = scripts / L"da3_depth.py";
    t.ai.da3Model = snapshot(L"models--depth-anything--DA3NESTED-GIANT-LARGE-1.1");
    t.ai.mogeModel = snapshot(L"models--microsoft--moge-2-vitl-normal") / L"model.pt";
    t.spirulaExe = scripts / L"spirula" / L"spirula.exe";
    t.refineScript = scripts / L"object_refine.py";
    return t;
}

}  // namespace tools
}  // namespace scan360::app
