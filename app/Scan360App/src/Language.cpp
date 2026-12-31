#include "Language.h"

#include "AppPaths.h"
#include "Names.h"

#include "scan360/StringUtil.h"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>

namespace scan360::app::Language {

namespace {

std::filesystem::path File() { return AppPaths::DataDir() / L"ui_lang.txt"; }

std::string& Code() {
    static std::string code = [] {
        std::string saved;
        std::ifstream(File()) >> saved;
        if (saved == "ko" || saved == "ja") return saved;
        return std::string(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE ? "ja" : "ko");
    }();
    return code;
}

// ja.js의 첫 {부터 마지막 }까지가 JSON이다
const nlohmann::json& Dictionary() {
    static const nlohmann::json words = [] {
        std::ifstream in(AppPaths::UiDir() / L"ja.js", std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        const size_t first = text.find('{'), last = text.rfind('}');
        if (first == std::string::npos || last == std::string::npos) return nlohmann::json::object();
        auto parsed = nlohmann::json::parse(text.begin() + first, text.begin() + last + 1, nullptr, false);
        return parsed.is_object() ? parsed : nlohmann::json::object();
    }();
    return words;
}

}  // namespace

const std::string& Current() { return Code(); }

void Set(const std::string& code) {
    if (code != "ko" && code != "ja") return;
    Code() = code;
    std::ofstream(File()) << code;
}

std::wstring ProgramName() { return Code() == "ja" ? names::kJapanese : names::kKorean; }

std::wstring Text(std::wstring_view ko) {
    if (Code() != "ja") return std::wstring(ko);
    std::string out;
    const std::string text = WideToUtf8(ko);
    for (size_t at = 0; at <= text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        out += Dictionary().value(line, line);
        if (end < text.size()) out += '\n';
        at = end + 1;
    }
    return Utf8ToWide(out);
}

}  // namespace scan360::app::Language
