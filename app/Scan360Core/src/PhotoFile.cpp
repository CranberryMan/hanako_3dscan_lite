// 사진 파일 읽기 (설명은 PhotoFile.h)

#define NOGDI
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "PhotoFile.h"

#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <opencv2/core/utility.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

namespace scan360 {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

struct ComScope {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

void Check(HRESULT hr, const char* why) {
    if (FAILED(hr)) throw std::runtime_error(why);
}

ComPtr<IWICImagingFactory> Factory() {
    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "Windows 이미지 기능을 쓸 수 없음");
    return factory;
}

// 폰 사진은 색 공간이 sRGB보다 넓은 때가 많다 (Display P3). 색 프로필대로 sRGB로 바꾸는 길을 만든다. 못 만들면 nullptr
ComPtr<IWICColorTransform> ToSrgb(IWICImagingFactory* factory, IWICBitmapSource* pixels, IWICColorContext* from) {
    ComPtr<IWICColorContext> to;
    ComPtr<IWICColorTransform> transform;
    if (FAILED(factory->CreateColorContext(&to)) || FAILED(to->InitializeFromExifColorSpace(1)) || FAILED(factory->CreateColorTransformer(&transform)) ||
        FAILED(transform->Initialize(pixels, from, to.Get(), GUID_WICPixelFormat24bppBGR)))
        return nullptr;
    return transform;
}

bool Copy(IWICBitmapSource* pixels, cv::Mat& bgr) {
    UINT w = 0, h = 0;
    if (FAILED(pixels->GetSize(&w, &h))) return false;
    bgr.create(static_cast<int>(h), static_cast<int>(w), CV_8UC3);
    return SUCCEEDED(pixels->CopyPixels(nullptr, static_cast<UINT>(bgr.step), static_cast<UINT>(bgr.step * h), bgr.data));
}

// ---------- Windows(WIC) ----------
PhotoFile LoadWithWindows(const fs::path& file) {
    const char* unreadable = "읽을 수 없는 사진 형식입니다. JPG나 PNG로 저장해서 더하세요";
    const auto factory = Factory();
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder), unreadable);
    Check(decoder->GetFrame(0, &frame), unreadable);

    PhotoFile out;
    int orientation = 1;
    ComPtr<IWICMetadataQueryReader> meta;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&meta))) {
        auto read = [&](const wchar_t* path, auto&& use) {
            for (const std::wstring root : {L"/app1/ifd", L"/ifd"}) {
                PROPVARIANT value;
                PropVariantInit(&value);
                if (SUCCEEDED(meta->GetMetadataByName((root + path).c_str(), &value))) use(value);
                PropVariantClear(&value);
            }
        };
        read(L"/{ushort=274}", [&](const PROPVARIANT& v) { if (v.vt == VT_UI2) orientation = v.uiVal; });
        read(L"/exif/{ushort=41989}", [&](const PROPVARIANT& v) { if (v.vt == VT_UI2) out.focal35 = v.uiVal; });
        read(L"/{ushort=272}", [&](const PROPVARIANT& v) { if (v.vt == VT_LPSTR && v.pszVal) out.camera = v.pszVal; });
    }

    UINT profiles = 0;
    ComPtr<IWICColorContext> from;
    ComPtr<IWICColorTransform> transform;
    if (SUCCEEDED(factory->CreateColorContext(&from)) && SUCCEEDED(frame->GetColorContexts(1, from.GetAddressOf(), &profiles)) && profiles)
        transform = ToSrgb(factory.Get(), frame.Get(), from.Get());
    if (!transform || !Copy(transform.Get(), out.bgr)) {
        ComPtr<IWICBitmapSource> pixels;
        Check(WICConvertBitmapSource(GUID_WICPixelFormat24bppBGR, frame.Get(), &pixels), unreadable);
        if (!Copy(pixels.Get(), out.bgr)) throw std::runtime_error(unreadable);
    }
    GUID container{};
    decoder->GetContainerFormat(&container);
    if (container == GUID_ContainerFormatHeif) orientation = 1;  // HEIC는 읽을 때 이미 돌려져 있다
    if (orientation >= 5) cv::transpose(out.bgr, out.bgr);       // EXIF 회전: 5~8은 가로세로가 바뀐다
    if (orientation == 2 || orientation == 6) cv::flip(out.bgr, out.bgr, 1);
    if (orientation == 3 || orientation == 7) cv::flip(out.bgr, out.bgr, -1);
    if (orientation == 4 || orientation == 8) cv::flip(out.bgr, out.bgr, 0);
    return out;
}

// ---------- HEIC (FFmpeg) ----------
bool IsHeic(const fs::path& file) {
    char head[12]{};
    std::ifstream(file, std::ios::binary).read(head, sizeof(head));
    const std::string_view type(head + 4, 4), brand(head + 8, 4);
    return type == "ftyp" && (brand == "heic" || brand == "heix" || brand == "heim" || brand == "heis" || brand == "mif1");
}

struct Free {
    void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
    void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
    void operator()(AVPacket* p) const { av_packet_free(&p); }
    void operator()(AVFrame* p) const { av_frame_free(&p); }
    void operator()(SwsContext* p) const { sws_freeContext(p); }
};
template <typename T>
using Owned = std::unique_ptr<T, Free>;

int Ok(int code) {
    if (code < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(code, text, sizeof(text));
        throw std::runtime_error(text);
    }
    return code;
}

// EXIF(TIFF 구조)에서 35mm 환산 초점거리와 카메라 이름만 읽는다
void ReadExif(const uint8_t* d, size_t size, PhotoFile& out) {
    if (size < 8) return;
    const bool big = d[0] == 'M';
    const auto num = [&](size_t at, int bytes) {
        uint32_t v = 0;
        for (int i = 0; i < bytes && at + bytes <= size; ++i) v |= static_cast<uint32_t>(d[at + i]) << 8 * (big ? bytes - 1 - i : i);
        return v;
    };
    const auto walk = [&](size_t at, bool top, const auto& self) -> void {
        const int n = static_cast<int>(num(at, 2));
        for (int i = 0; i < n; ++i) {
            const size_t e = at + 2 + 12 * static_cast<size_t>(i);
            const uint32_t tag = num(e, 2), type = num(e + 2, 2), count = num(e + 4, 4);
            if (tag == 0x8769 && top) self(num(e + 8, 4), false, self);
            if (tag == 0xA405) out.focal35 = num(e + 8, type == 4 ? 4 : 2);
            if (tag == 0x0110 && type == 2) {
                const size_t from = count > 4 ? num(e + 8, 4) : e + 8;
                if (count < 256 && from + count <= size) out.camera.assign(reinterpret_cast<const char*>(d + from), strnlen(reinterpret_cast<const char*>(d + from), count));
            }
        }
    };
    walk(num(4, 4), true, walk);
}

// 폰의 HEIC는 512픽셀 조각 수십 개를 HEVC로 따로 눌러 담고, 색 프로필·회전·EXIF를 곁에 적는다.
// 미리보기, 깊이, HDR 밝기 지도도 함께 들어 있으므로 대표 그림만 고른다
PhotoFile LoadHeic(const fs::path& file) {
    AVFormatContext* opened = nullptr;
    Ok(avformat_open_input(&opened, WideToUtf8(file.wstring()).c_str(), nullptr, nullptr));
    const Owned<AVFormatContext> in(opened);
    const AVStreamGroup* grid = nullptr;
    for (unsigned g = 0; g < in->nb_stream_groups; ++g) {
        const auto* group = in->stream_groups[g];
        if (group->type == AV_STREAM_GROUP_PARAMS_TILE_GRID && (!grid || group->disposition & AV_DISPOSITION_DEFAULT)) grid = group;
    }
    const AVStream* single = nullptr;  // 조각내지 않은 그림
    for (unsigned s = 0; s < in->nb_streams; ++s)
        if (const auto* st = in->streams[s]; st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && (!single || st->disposition & AV_DISPOSITION_DEFAULT)) single = st;
    if (single && single->disposition & AV_DISPOSITION_DEFAULT && !(grid && grid->disposition & AV_DISPOSITION_DEFAULT)) grid = nullptr;
    if (!grid && !single) throw std::runtime_error("그림이 없음");

    struct Tile {
        const AVStream* stream;
        int x, y;
        Owned<AVPacket> data;
    };
    std::vector<Tile> tiles;
    cv::Size canvas;
    cv::Rect shown;
    if (grid) {
        const auto* p = grid->params.tile_grid;
        for (unsigned k = 0; k < p->nb_tiles; ++k) tiles.push_back({grid->entries[p->offsets[k].idx]->stream, p->offsets[k].horizontal, p->offsets[k].vertical, nullptr});
        canvas = {p->coded_width, p->coded_height};
        shown = {p->horizontal_offset, p->vertical_offset, p->width, p->height};
    } else {
        tiles.push_back({single, 0, 0, nullptr});
        canvas = {single->codecpar->width, single->codecpar->height};
        shown = {{0, 0}, canvas};
    }
    if (canvas.width <= 0 || canvas.height <= 0 || canvas.width > 32768 || canvas.height > 32768 || shown.area() <= 0 || (shown & cv::Rect({0, 0}, canvas)) != shown)
        throw std::runtime_error("그림 크기가 이상함");
    for (const auto& t : tiles)
        if (t.x < 0 || t.y < 0 || t.x >= canvas.width || t.y >= canvas.height) throw std::runtime_error("조각의 자리가 그림 밖임");
    for (Owned<AVPacket> packet(av_packet_alloc()); av_read_frame(in.get(), packet.get()) >= 0; av_packet_unref(packet.get()))
        for (auto& t : tiles)
            if (t.stream->index == packet->stream_index && !t.data) t.data.reset(av_packet_clone(packet.get()));

    // 조각을 풀어 YUV 그대로 한 장에 모은 뒤 한 번에 RGB로 바꾼다 (조각마다 바꾸면 색이 조각 경계에서 끊긴다)
    Owned<AVFrame> whole;
    std::mutex lock;
    std::string problem;
    cv::parallel_for_(cv::Range(0, static_cast<int>(tiles.size())), [&](const cv::Range& range) {
        for (int k = range.start; k < range.end; ++k) try {
                const auto& t = tiles[k];
                if (!t.data) throw std::runtime_error("조각이 빠져 있음");
                const auto* codec = avcodec_find_decoder(t.stream->codecpar->codec_id);
                if (!codec) throw std::runtime_error("풀 수 없는 압축 방식");
                const Owned<AVCodecContext> dec(avcodec_alloc_context3(codec));
                Ok(avcodec_parameters_to_context(dec.get(), t.stream->codecpar));
                dec->thread_count = 1;
                Ok(avcodec_open2(dec.get(), codec, nullptr));
                Ok(avcodec_send_packet(dec.get(), t.data.get()));
                Ok(avcodec_send_packet(dec.get(), nullptr));
                const Owned<AVFrame> frame(av_frame_alloc());
                Ok(avcodec_receive_frame(dec.get(), frame.get()));
                const auto* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
                {
                    const std::lock_guard hold(lock);
                    if (!whole) {
                        Owned<AVFrame> f(av_frame_alloc());
                        f->format = frame->format;
                        f->width = canvas.width;
                        f->height = canvas.height;
                        f->colorspace = frame->colorspace;
                        f->color_range = frame->color_range;
                        Ok(av_frame_get_buffer(f.get(), 0));
                        whole = std::move(f);
                    }
                    if (whole->format != frame->format) throw std::runtime_error("조각의 형식이 서로 다름");
                }
                const int bytes = format->comp[0].step;
                for (int c = 0; c < av_pix_fmt_count_planes(static_cast<AVPixelFormat>(frame->format)); ++c) {
                    const int sx = c ? format->log2_chroma_w : 0, sy = c ? format->log2_chroma_h : 0;
                    const int w = (std::min(frame->width, canvas.width - t.x) + (1 << sx) - 1) >> sx, h = (std::min(frame->height, canvas.height - t.y) + (1 << sy) - 1) >> sy;
                    for (int y = 0; y < h; ++y)
                        std::memcpy(whole->data[c] + static_cast<ptrdiff_t>((t.y >> sy) + y) * whole->linesize[c] + static_cast<ptrdiff_t>(t.x >> sx) * bytes,
                                    frame->data[c] + static_cast<ptrdiff_t>(y) * frame->linesize[c], static_cast<size_t>(w) * bytes);
                }
            } catch (const std::exception& e) {
                const std::lock_guard hold(lock);
                problem = e.what();
            }
    });
    if (!problem.empty() || !whole) throw std::runtime_error(problem);

    PhotoFile out;
    cv::Mat bgr(canvas, CV_8UC3);
    const Owned<SwsContext> sws(sws_getContext(canvas.width, canvas.height, static_cast<AVPixelFormat>(whole->format), canvas.width, canvas.height, AV_PIX_FMT_BGR24,
                                               SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND, nullptr, nullptr, nullptr));
    if (!sws) throw std::runtime_error("색을 바꿀 수 없음");
    // 적혀 있지 않으면 HEIF의 약속대로 BT.601, 0~255
    const int space = whole->colorspace == AVCOL_SPC_UNSPECIFIED ? SWS_CS_ITU601 : whole->colorspace;
    sws_setColorspaceDetails(sws.get(), sws_getCoefficients(space), whole->color_range != AVCOL_RANGE_MPEG, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    uint8_t* to[]{bgr.data};
    const int step[]{static_cast<int>(bgr.step)};
    Ok(sws_scale(sws.get(), whole->data, whole->linesize, 0, canvas.height, to, step));
    out.bgr = bgr(shown);

    const auto side = [&](AVPacketSideDataType type) -> const AVPacketSideData* {
        if (const auto* s = grid ? av_packet_side_data_get(grid->coded_side_data, grid->nb_coded_side_data, type) : nullptr) return s;
        const auto* par = tiles[0].stream->codecpar;
        return av_packet_side_data_get(par->coded_side_data, par->nb_coded_side_data, type);
    };
    if (const auto* icc = side(AV_PKT_DATA_ICC_PROFILE)) {
        const auto factory = Factory();
        ComPtr<IWICColorContext> from;
        ComPtr<IWICBitmap> bitmap;
        const auto image = out.bgr.isContinuous() ? out.bgr : out.bgr.clone();
        if (SUCCEEDED(factory->CreateColorContext(&from)) && SUCCEEDED(from->InitializeFromMemory(icc->data, static_cast<UINT>(icc->size))) &&
            SUCCEEDED(factory->CreateBitmapFromMemory(static_cast<UINT>(image.cols), static_cast<UINT>(image.rows), GUID_WICPixelFormat24bppBGR,
                                                      static_cast<UINT>(image.step), static_cast<UINT>(image.step * image.rows), image.data, &bitmap)))
            if (const auto transform = ToSrgb(factory.Get(), bitmap.Get(), from.Get()); transform)
                if (cv::Mat srgb; Copy(transform.Get(), srgb)) out.bgr = srgb;
    }
    if (const auto* turn = side(AV_PKT_DATA_DISPLAYMATRIX); turn && turn->size >= 9 * sizeof(int32_t)) {
        // 90도 단위의 회전과 뒤집기: x' = a x + c y, y' = b x + d y
        int32_t m[9];
        std::memcpy(m, turn->data, sizeof(m));
        const bool across = !m[0];
        if (across) cv::transpose(out.bgr, out.bgr);
        const bool flipX = (across ? m[3] : m[0]) < 0, flipY = (across ? m[1] : m[4]) < 0;
        if (flipX || flipY) cv::flip(out.bgr, out.bgr, flipX && flipY ? -1 : flipX ? 1 : 0);
    }
    if (!out.bgr.isContinuous()) out.bgr = out.bgr.clone();

    if (const auto* exif = side(AV_PKT_DATA_EXIF)) ReadExif(exif->data, exif->size, out);
    if (!out.focal35) {
        // FFmpeg가 넘겨주지 않으면 파일에서 직접 찾는다
        std::ifstream raw(file, std::ios::binary);
        const std::string all((std::istreambuf_iterator<char>(raw)), {});
        for (const std::string_view head : {std::string_view("Exif\0\0II*\0", 10), std::string_view("Exif\0\0MM\0*", 10)})
            if (const auto at = all.find(head); at != std::string::npos) ReadExif(reinterpret_cast<const uint8_t*>(all.data()) + at + 6, all.size() - at - 6, out);
    }
    return out;
}

}  // namespace

PhotoFile LoadPhoto(const fs::path& file, PhotoReader reader) {
    const ComScope com;
    if (reader == PhotoReader::FFmpeg) return LoadHeic(file);
    if (reader == PhotoReader::Auto && IsHeic(file)) try {
            return LoadHeic(file);
        } catch (const std::exception& e) {  // 모르는 구조면 Windows에 맡긴다 (HEVC 확장이 있으면 열린다)
            Log::Warn("HEIC를 직접 열지 못해 Windows로 엶: " + WideToUtf8(file.filename().wstring()) + ": " + e.what());
        }
    return LoadWithWindows(file);
}

}  // namespace scan360
