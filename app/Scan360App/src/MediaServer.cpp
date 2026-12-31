#include "MediaServer.h"

#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <wil/resource.h>
#include <wrl.h>

#include <algorithm>
#include <cwctype>
#include <format>
#include <string_view>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

namespace scan360::app {

namespace fs = std::filesystem;

namespace {

std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

// 파일을 디스크에서 바로 읽는 읽기 전용 스트림.
// WebView2는 응답 스트림을 백그라운드 스레드에서 읽으므로 FtmBase(자유 스레드)로 만든다.
class FileStream : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IStream, FtmBase> {
public:
    HRESULT RuntimeClassInitialize(const fs::path& path, uint64_t size) {
        file_.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file_) return HRESULT_FROM_WIN32(GetLastError());
        size_ = size;
        return S_OK;
    }

    // ISequentialStream
    STDMETHODIMP Read(void* pv, ULONG cb, ULONG* pcbRead) override {
        if (pcbRead) *pcbRead = 0;
        if (!pv) return STG_E_INVALIDPOINTER;
        const DWORD want = static_cast<DWORD>(std::min<uint64_t>(cb, size_ > at_ ? size_ - at_ : 0));
        if (want == 0) return S_FALSE;
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(at_);
        ov.OffsetHigh = static_cast<DWORD>(at_ >> 32);
        DWORD got = 0;
        if (!ReadFile(file_.get(), pv, want, &got, &ov)) return HRESULT_FROM_WIN32(GetLastError());
        at_ += got;
        if (pcbRead) *pcbRead = got;
        return got < cb ? S_FALSE : S_OK;
    }
    STDMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }

    // IStream
    STDMETHODIMP Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* newPos) override {
        int64_t base = 0;
        switch (origin) {
            case STREAM_SEEK_SET: base = 0; break;
            case STREAM_SEEK_CUR: base = static_cast<int64_t>(at_); break;
            case STREAM_SEEK_END: base = static_cast<int64_t>(size_); break;
            default: return STG_E_INVALIDFUNCTION;
        }
        const int64_t to = base + move.QuadPart;
        if (to < 0) return STG_E_INVALIDFUNCTION;
        at_ = static_cast<uint64_t>(to);
        if (newPos) newPos->QuadPart = at_;
        return S_OK;
    }
    STDMETHODIMP Stat(STATSTG* st, DWORD) override {
        if (!st) return STG_E_INVALIDPOINTER;
        *st = {};
        st->type = STGTY_STREAM;
        st->cbSize.QuadPart = size_;
        st->grfMode = STGM_READ;
        return S_OK;
    }
    STDMETHODIMP SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
    STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    STDMETHODIMP Commit(DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Revert() override { return E_NOTIMPL; }
    STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }

private:
    wil::unique_hfile file_;
    uint64_t size_ = 0, at_ = 0;
};

std::wstring PercentDecode(std::wstring_view s) {
    std::string bytes;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'%' && i + 2 < s.size() && std::iswxdigit(s[i + 1]) && std::iswxdigit(s[i + 2])) {
            bytes.push_back(static_cast<char>(std::stoi(std::wstring(s.substr(i + 1, 2)), nullptr, 16)));
            i += 2;
        } else {
            bytes += WideToUtf8(std::wstring(1, s[i]));
        }
    }
    return Utf8ToWide(bytes);
}

const wchar_t* ContentType(const fs::path& path) {
    const std::wstring ext = Lower(path.extension().wstring());
    return ext == L".jpg" || ext == L".jpeg" ? L"image/jpeg" : ext == L".png" ? L"image/png" : L"application/octet-stream";
}

}  // namespace

HRESULT MediaServer::Attach(ICoreWebView2* webview, ICoreWebView2Environment* env, std::wstring allowedOrigin) {
    env_ = env;
    allowedOrigin_ = std::move(allowedOrigin);
    const std::wstring filter = std::wstring(L"https://") + kHost + L"/*";
    HRESULT hr = webview->AddWebResourceRequestedFilter(filter.c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    if (FAILED(hr)) return hr;
    EventRegistrationToken token{};
    return webview->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) { return OnRequest(args); })
            .Get(),
        &token);
}

void MediaServer::SetProjectFolder(const fs::path& folder) {
    std::lock_guard lock(mutex_);
    std::error_code ec;
    projectFolder_ = folder.empty() ? fs::path{} : fs::weakly_canonical(folder, ec);
}

fs::path MediaServer::Find(const std::wstring& relative) const {
    fs::path root;
    {
        std::lock_guard lock(mutex_);
        root = projectFolder_;
    }
    const fs::path rel = fs::path(relative).lexically_normal();
    if (root.empty() || rel.empty() || rel.is_absolute() || rel.has_root_name() || rel.begin()->wstring() == L"..") return {};
    std::error_code ec;
    const fs::path full = fs::weakly_canonical(root / rel, ec);
    const auto [rootEnd, fullIt] = std::mismatch(root.begin(), root.end(), full.begin(), full.end());
    return !ec && rootEnd == root.end() && fs::is_regular_file(full, ec) ? full : fs::path{};
}

HRESULT MediaServer::OnRequest(ICoreWebView2WebResourceRequestedEventArgs* args) {
    wil::com_ptr<ICoreWebView2WebResourceRequest> request;
    args->get_Request(&request);
    wil::unique_cotaskmem_string uri, method;
    request->get_Uri(&uri);
    request->get_Method(&method);

    auto respond = [&](IStream* body, int status, const wchar_t* reason, const std::wstring& headers) {
        wil::com_ptr<ICoreWebView2WebResourceResponse> response;
        const std::wstring all = headers + L"Access-Control-Allow-Origin: " + allowedOrigin_ +
                                 L"\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff";
        if (SUCCEEDED(env_->CreateWebResourceResponse(body, status, reason, all.c_str(), &response)))
            args->put_Response(response.get());
    };

    const std::wstring prefix = std::wstring(L"https://") + kHost + L"/project/";
    std::wstring_view rest = uri.get();
    rest = rest.starts_with(prefix) ? rest.substr(prefix.size()) : std::wstring_view();
    rest = rest.substr(0, rest.find_first_of(L"?#"));
    if (std::wstring_view(method.get()) != L"GET") {
        respond(nullptr, 405, L"Method Not Allowed", L"");
        return S_OK;
    }
    const fs::path path = Find(PercentDecode(rest));
    std::error_code ec;
    const uint64_t size = path.empty() ? 0 : fs::file_size(path, ec);
    if (path.empty() || ec) {
        Log::Warn("파일 요청 거부 (프로젝트에 없는 파일): " + WideToUtf8(rest));
        respond(nullptr, 404, L"Not Found", L"");
        return S_OK;
    }
    Microsoft::WRL::ComPtr<FileStream> stream;
    if (FAILED(Microsoft::WRL::MakeAndInitialize<FileStream>(&stream, path, size))) {
        Log::Error("파일을 열 수 없음: " + WideToUtf8(path.wstring()));
        respond(nullptr, 500, L"Internal Server Error", L"");
        return S_OK;
    }
    respond(stream.Get(), 200, L"OK", std::format(L"Content-Type: {}\r\nContent-Length: {}\r\n", ContentType(path), size));
    return S_OK;
}

}  // namespace scan360::app
