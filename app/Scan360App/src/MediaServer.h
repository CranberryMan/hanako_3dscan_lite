#pragma once

#include <windows.h>

#include <wil/com.h>
#include <WebView2.h>

#include <filesystem>
#include <mutex>
#include <string>

namespace scan360::app {

// https://media.scan360/project/<상대 경로> 요청을 WebView2 안에서 직접 받아, 열린 프로젝트의 파일(사진, 3D 화면의 메시와 텍스처)을 내보낸다.
//
// 왜 가상 호스트 매핑(SetVirtualHostNameToFolderMapping)을 쓰지 않나:
//   프로젝트 폴더는 실행 중에 정해지는데, 페이지가 열린 뒤에 추가·변경한 매핑은 그 페이지에 적용되지 않는다
//   (WebView2 런타임 158에서 확인). 페이지를 새로 고치면 UI 상태가 사라진다.
//
// 동작:
//   - 열린 프로젝트의 폴더 안에 있는 것만 내보낸다.
//   - 메모리에 파일을 올리지 않고, WebView2가 읽을 때 디스크에서 읽는다.
//   - WebGL 텍스처로 쓰려면 CORS 허용이 필요해서 앱 출처(https://app.scan360)만 허용한다.
//   - Cache-Control: no-store. 결과물이 WebView2 캐시(사용자 데이터 폴더)에 쌓이지 않게 한다.
class MediaServer {
public:
    static constexpr const wchar_t* kHost = L"media.scan360";

    // WebView가 만들어진 뒤 한 번 부른다.
    HRESULT Attach(ICoreWebView2* webview, ICoreWebView2Environment* env, std::wstring allowedOrigin);

    // 내보낼 프로젝트 폴더를 바꾼다. 비면 아무것도 내보내지 않는다
    void SetProjectFolder(const std::filesystem::path& folder);

private:
    HRESULT OnRequest(ICoreWebView2WebResourceRequestedEventArgs* args);
    // 주소의 project/ 뒤 → 전체 경로. 폴더 밖이거나 없으면 빈 경로
    std::filesystem::path Find(const std::wstring& relative) const;

    wil::com_ptr<ICoreWebView2Environment> env_;
    std::wstring allowedOrigin_;
    mutable std::mutex mutex_;
    std::filesystem::path projectFolder_;
};

}  // namespace scan360::app
