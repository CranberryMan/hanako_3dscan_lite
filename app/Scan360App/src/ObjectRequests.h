#pragma once
// 화면이 보낸 설정(JSON) → 옵션, 모델과 외부 도구 찾기

#include <nlohmann/json.hpp>

#include "scan360/Objects.h"

namespace scan360::app {

namespace request {
ObjectOptions Object(const nlohmann::json& payload);
ObjectExportOptions ObjectExport(const nlohmann::json& payload);
}  // namespace request

// 실행 파일 위치로 모델과 외부 도구를 찾는다. 없으면 있어야 할 자리를 돌려준다 (ObjectTools::Missing이 살핀다)
namespace tools {
ObjectTools FindObjectTools();
}  // namespace tools

}  // namespace scan360::app
