#include "MediaPreview.h"

#include <d3d10.h>   // ID3D10Multithread
#include <mfapi.h>
#include <mfmediaengine.h>
#include <propvarutil.h>
#include <wincodec.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <mutex>
#include <vector>

#include "model/Bitmap.h"
#include "win32/Win32Util.h"

#ifdef GetCurrentTime   // winbase.h: macro trùng tên IMFMediaEngine::GetCurrentTime
#undef GetCurrentTime
#endif

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kClassName[] = L"ExplorerPlus.MediaPreview";
constexpr UINT     kMsgEngine = WM_APP + 71;      // wp = phiên, lp = MF_MEDIA_ENGINE_EVENT
constexpr UINT     kMsgAnimProgress = WM_APP + 72; // wp = phiên: luồng giải mã có thêm khung / xong
constexpr UINT_PTR kVideoTimer = 1;
constexpr UINT_PTR kAnimTimer = 2;
constexpr UINT     kMaxAnimSide = 1024;                    // khung lớn hơn: thu nhỏ
constexpr size_t   kMaxAnimBytes = size_t{256} << 20;      // tổng bộ nhớ các khung đã giải mã
constexpr UINT     kMaxVideoPixels = 1920 * 1080;          // texture đích (panel xem trước nhỏ hơn nhiều)

bool EndsWith(std::string_view name, std::string_view ext) {
    if (name.size() < ext.size()) return false;
    const std::string_view tail = name.substr(name.size() - ext.size());
    for (size_t i = 0; i < ext.size(); ++i) {
        char c = tail[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != ext[i]) return false;
    }
    return true;
}

// Số nguyên từ metadata WIC (kiểu VT_UI1 / UI2 / UI4 / I4 / UI8 tuỳ codec). nullopt: không có.
std::optional<uint64_t> QueryNumber(IWICMetadataQueryReader* reader, const wchar_t* name) {
    if (!reader) return std::nullopt;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (FAILED(reader->GetMetadataByName(name, &v))) return std::nullopt;
    std::optional<uint64_t> out;
    switch (v.vt) {
    case VT_UI1: out = v.bVal; break;
    case VT_UI2: out = v.uiVal; break;
    case VT_UI4: out = v.ulVal; break;
    case VT_I4: if (v.lVal >= 0) out = static_cast<uint64_t>(v.lVal); break;
    case VT_UI8: out = v.uhVal.QuadPart; break;
    case VT_BOOL: out = v.boolVal ? 1 : 0; break;
    default: break;
    }
    PropVariantClear(&v);
    return out;
}

// Khung PBGRA (w × h) → Bitmap, thu nhỏ (giữ tỉ lệ) nếu vượt kMaxAnimSide.
bool ToBitmap(IWICImagingFactory* wic, const std::vector<uint32_t>& pixels, UINT w, UINT h, Bitmap& out) {
    UINT ow = w, oh = h;
    if (std::max(w, h) > kMaxAnimSide) {
        const double s = static_cast<double>(kMaxAnimSide) / std::max(w, h);
        ow = std::max(1u, static_cast<UINT>(w * s));
        oh = std::max(1u, static_cast<UINT>(h * s));
    }
    out.width = ow;
    out.height = oh;
    out.stride = ow * 4;
    out.pixels.resize(static_cast<size_t>(out.stride) * oh);
    if (ow == w && oh == h) {
        std::memcpy(out.pixels.data(), pixels.data(), out.pixels.size());
        return true;
    }
    ComPtr<IWICBitmap> src;
    if (FAILED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, w * h * 4,
                                           reinterpret_cast<BYTE*>(const_cast<uint32_t*>(pixels.data())), &src)))
        return false;
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(src.Get(), ow, oh, WICBitmapInterpolationModeFant)))
        return false;
    return SUCCEEDED(scaler->CopyPixels(nullptr, out.stride, static_cast<UINT>(out.pixels.size()), out.pixels.data()));
}

} // namespace

// ---------------------------------------------------------------------------
// Ảnh động: dữ liệu dùng chung với luồng giải mã
// ---------------------------------------------------------------------------

struct MediaPreview::Animation {
    std::mutex          mutex;
    std::vector<Bitmap> frames;
    std::vector<UINT>   delays;   // ms
    bool                done = false;
    bool                failed = false;
    std::atomic<bool>   cancel{false};
    HWND                notify = nullptr;
    uint64_t            session = 0;

    void Post() { PostMessageW(notify, kMsgAnimProgress, static_cast<WPARAM>(session), 0); }
};

// Giải mã mọi khung (chạy trên luồng riêng). GIF: tự ghép khung; định dạng khác: khung đã đầy đủ.
void MediaPreview::DecodeAnimation(const std::shared_ptr<Animation>& a, const std::wstring& file) {
    win32::ComScope com;
    auto finish = [&](bool failed) {
        {
            std::lock_guard lock(a->mutex);
            a->done = true;
            a->failed = failed && a->frames.empty();
        }
        a->Post();
    };
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                              &decoder)))
        return finish(true);
    UINT count = 0;
    decoder->GetFrameCount(&count);
    GUID container{};
    decoder->GetContainerFormat(&container);
    const bool gif = container == GUID_ContainerFormatGif;

    // GIF: cỡ "màn hình logic" (mọi khung đặt trên đó).
    UINT canvasW = 0, canvasH = 0;
    if (gif) {
        ComPtr<IWICMetadataQueryReader> meta;
        if (SUCCEEDED(decoder->GetMetadataQueryReader(&meta))) {
            canvasW = static_cast<UINT>(QueryNumber(meta.Get(), L"/logscrdesc/Width").value_or(0));
            canvasH = static_cast<UINT>(QueryNumber(meta.Get(), L"/logscrdesc/Height").value_or(0));
        }
    }
    std::vector<uint32_t> canvas, saved, pixels;
    UINT prevDisposal = 0;
    RECT prevRect{};
    size_t bytes = 0;
    for (UINT i = 0; i < count; ++i) {
        if (a->cancel) return;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(i, &frame))) break;
        UINT fw = 0, fh = 0;
        frame->GetSize(&fw, &fh);
        if (!fw || !fh) break;
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wic->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                    WICBitmapPaletteTypeMedianCut)))
            break;
        pixels.assign(static_cast<size_t>(fw) * fh, 0);
        if (FAILED(conv->CopyPixels(nullptr, fw * 4, fw * fh * 4, reinterpret_cast<BYTE*>(pixels.data())))) break;
        ComPtr<IWICMetadataQueryReader> meta;
        frame->GetMetadataQueryReader(&meta);
        UINT delay = 0;
        UINT outW = fw, outH = fh;
        const std::vector<uint32_t>* out = &pixels;
        if (gif) {
            delay = static_cast<UINT>(QueryNumber(meta.Get(), L"/grctlext/Delay").value_or(0) * 10);
            const UINT disposal = static_cast<UINT>(QueryNumber(meta.Get(), L"/grctlext/Disposal").value_or(0));
            const UINT left = static_cast<UINT>(QueryNumber(meta.Get(), L"/imgdesc/Left").value_or(0));
            const UINT top = static_cast<UINT>(QueryNumber(meta.Get(), L"/imgdesc/Top").value_or(0));
            if (!canvasW || !canvasH) {
                canvasW = fw;
                canvasH = fh;
            }
            if (canvas.empty()) canvas.assign(static_cast<size_t>(canvasW) * canvasH, 0);
            // Xử lý khung trước: 2 = xoá vùng của nó về trong suốt, 3 = trả lại như trước khi vẽ nó.
            if (prevDisposal == 2) {
                for (LONG y = prevRect.top; y < prevRect.bottom; ++y)
                    std::fill_n(canvas.begin() + static_cast<ptrdiff_t>(y) * canvasW + prevRect.left,
                                prevRect.right - prevRect.left, 0u);
            } else if (prevDisposal == 3 && saved.size() == canvas.size()) {
                canvas = saved;
            }
            if (disposal == 3) saved = canvas;
            const UINT right = std::min(canvasW, left + fw), bottom = std::min(canvasH, top + fh);
            for (UINT y = top; y < bottom; ++y) {
                const uint32_t* src = pixels.data() + static_cast<size_t>(y - top) * fw;
                uint32_t* dst = canvas.data() + static_cast<size_t>(y) * canvasW;
                for (UINT x = left; x < right; ++x)
                    if (src[x - left] >> 24) dst[x] = src[x - left];   // GIF: trong suốt là nhị phân
            }
            prevDisposal = disposal;
            prevRect = RECT{static_cast<LONG>(std::min(left, canvasW)), static_cast<LONG>(std::min(top, canvasH)),
                            static_cast<LONG>(right), static_cast<LONG>(bottom)};
            out = &canvas;
            outW = canvasW;
            outH = canvasH;
        } else {
            delay = static_cast<UINT>(QueryNumber(meta.Get(), L"/ANMF/FrameDuration").value_or(0));
        }
        if (delay < 20) delay = 100;   // như trình duyệt: 0 / 10 ms coi là 100 ms
        Bitmap bmp;
        if (!ToBitmap(wic.Get(), *out, outW, outH, bmp)) break;
        bytes += bmp.pixels.size();
        const bool first = i == 0;
        {
            std::lock_guard lock(a->mutex);
            a->frames.push_back(std::move(bmp));
            a->delays.push_back(delay);
        }
        if (first) a->Post();   // phát được ngay khung đầu
        if (bytes > kMaxAnimBytes) break;   // quá dài / quá lớn: phát vòng phần đã có
    }
    finish(true);
}

// ---------------------------------------------------------------------------
// Video: thông báo từ Media Engine (luồng của Media Foundation) → UI thread
// ---------------------------------------------------------------------------

class MediaPreview::EngineNotify
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          IMFMediaEngineNotify> {
public:
    EngineNotify(HWND hwnd, uint64_t session) : hwnd_(hwnd), session_(session) {}
    void Detach() { hwnd_.store(nullptr); }
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR, DWORD) override {
        if (HWND h = hwnd_.load()) PostMessageW(h, kMsgEngine, static_cast<WPARAM>(session_), event);
        return S_OK;
    }
private:
    std::atomic<HWND> hwnd_;
    uint64_t          session_;
};

// ---------------------------------------------------------------------------

MediaPreview::Kind MediaPreview::KindFor(std::string_view name) {
    for (std::string_view ext : {".gif", ".webp"})
        if (EndsWith(name, ext)) return Kind::Animation;
    for (std::string_view ext : {".mp4", ".m4v", ".mov", ".wmv", ".avi", ".mkv", ".webm", ".mpg", ".mpeg", ".ts",
                                 ".m2ts", ".mts", ".3gp", ".3g2", ".asf"})
        if (EndsWith(name, ext)) return Kind::Video;
    return Kind::None;
}

MediaPreview::MediaPreview(std::function<void()> invalidate) : invalidate_(std::move(invalidate)) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kClassName;
        registered = RegisterClassExW(&wc) != 0;
    }
    msgWnd_ = CreateWindowExW(0, kClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr),
                              this);
}

MediaPreview::~MediaPreview() {
    Stop();
    if (msgWnd_) DestroyWindow(msgWnd_);
    if (mfStarted_) MFShutdown();
}

LRESULT CALLBACK MediaPreview::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<MediaPreview*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case kMsgEngine:
        if (static_cast<uint64_t>(wp) == self->session_ && self->engine_) self->OnEngineEvent(static_cast<DWORD>(lp));
        return 0;
    case kMsgAnimProgress:
        if (static_cast<uint64_t>(wp) == self->session_ && self->anim_) {
            bool failed = false;
            UINT firstDelay = 0;
            {
                std::lock_guard lock(self->anim_->mutex);
                failed = self->anim_->failed;
                if (!self->anim_->frames.empty()) firstDelay = self->anim_->delays[self->animFrame_];
            }
            if (failed) self->Fail(L"Couldn't decode this image.");
            // Khung đầu vừa có: hiện nó đủ thời lượng rồi mới sang khung sau.
            else if (firstDelay && self->animPlaying_ && !self->animTimerArmed_) self->ScheduleAnimation(firstDelay);
            self->frameDirty_ = true;
            self->invalidate_();
        }
        return 0;
    case WM_TIMER:
        if (wp == kVideoTimer) self->OnVideoTick();
        else if (wp == kAnimTimer) self->OnAnimationTick();
        return 0;
    default: return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void MediaPreview::Fail(std::wstring message) {
    failed_ = true;
    error_ = std::move(message);
    if (msgWnd_) {
        KillTimer(msgWnd_, kVideoTimer);
        KillTimer(msgWnd_, kAnimTimer);
    }
    animPlaying_ = animTimerArmed_ = false;
    invalidate_();
}

void MediaPreview::Start(const Path& path, Kind kind, ID3D11Device* device, uint64_t deviceGeneration) {
    Stop();
    if (kind == Kind::None || !msgWnd_) return;
    kind_ = kind;
    path_ = path;
    ++session_;
    deviceGeneration_ = deviceGeneration;
    failed_ = false;
    error_.clear();
    const std::wstring file = win32::ToShellPath(path);

    if (kind == Kind::Animation) {
        anim_ = std::make_shared<Animation>();
        anim_->notify = msgWnd_;
        anim_->session = session_;
        animFrame_ = 0;
        animPlaying_ = true;
        frameDirty_ = true;
        animThread_ = std::thread([a = anim_, file] { DecodeAnimation(a, file); });
        invalidate_();
        return;
    }

    // Video.
    if (!device) return Fail(L"Video playback needs a graphics device.");
    if (!mfStarted_) {
        if (FAILED(MFStartup(MF_VERSION))) return Fail(L"Media Foundation isn't available on this system.");
        mfStarted_ = true;
    }
    device_ = device;
    if (ComPtr<ID3D10Multithread> mt; SUCCEEDED(device_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    UINT token = 0;
    ComPtr<IMFMediaEngineClassFactory> factory;
    ComPtr<IMFAttributes> attrs;
    HRESULT hr = MFCreateDXGIDeviceManager(&token, &dxgiManager_);
    if (SUCCEEDED(hr)) hr = dxgiManager_->ResetDevice(device_.Get(), token);
    if (SUCCEEDED(hr))
        hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) hr = MFCreateAttributes(&attrs, 3);
    if (SUCCEEDED(hr)) {
        notify_ = Microsoft::WRL::Make<EngineNotify>(msgWnd_, session_);
        attrs->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, dxgiManager_.Get());
        attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify_.Get());
        attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
        hr = factory->CreateInstance(0, attrs.Get(), &engine_);
    }
    if (FAILED(hr)) {
        engine_.Reset();
        return Fail(L"Couldn't start the video player.");
    }
    BSTR url = SysAllocString(file.c_str());
    hr = engine_->SetSource(url);
    SysFreeString(url);
    if (FAILED(hr)) return Fail(L"Couldn't open this video.");
    engine_->Play();
    SetTimer(msgWnd_, kVideoTimer, USER_TIMER_MINIMUM, nullptr);   // ≈ 60 lần/giây: lấy khung mới nếu có
    invalidate_();
}

void MediaPreview::Stop() {
    if (msgWnd_) {
        KillTimer(msgWnd_, kVideoTimer);
        KillTimer(msgWnd_, kAnimTimer);
    }
    ++session_;   // thông báo còn trong hàng đợi bị bỏ
    if (notify_) notify_->Detach();
    if (engine_) engine_->Shutdown();
    engine_.Reset();
    notify_.Reset();
    dxgiManager_.Reset();
    texture_.Reset();
    device_.Reset();
    videoW_ = videoH_ = 0;
    haveFrame_ = audioOnly_ = false;
    if (anim_) anim_->cancel = true;
    if (animThread_.joinable()) animThread_.join();   // huỷ giữa hai khung: chờ tối đa một khung
    anim_.reset();
    animPlaying_ = animTimerArmed_ = false;
    animFrame_ = 0;
    bitmap_.Reset();
    bitmapDc_ = nullptr;
    kind_ = Kind::None;
    path_ = Path();
    failed_ = false;
    error_.clear();
}

void MediaPreview::OnEngineEvent(DWORD event) {
    switch (event) {
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA: {
        DWORD w = 0, h = 0;
        if (engine_->HasVideo() && SUCCEEDED(engine_->GetNativeVideoSize(&w, &h)) && w && h) {
            if (static_cast<uint64_t>(w) * h > kMaxVideoPixels) {
                const double s = std::sqrt(static_cast<double>(kMaxVideoPixels) / (static_cast<double>(w) * h));
                w = std::max<DWORD>(2, static_cast<DWORD>(w * s));
                h = std::max<DWORD>(2, static_cast<DWORD>(h * s));
            }
            videoW_ = w;
            videoH_ = h;
            CreateVideoTexture();
        } else {
            audioOnly_ = true;
        }
        break;
    }
    case MF_MEDIA_ENGINE_EVENT_ERROR: {
        USHORT code = MF_MEDIA_ENGINE_ERR_NOERROR;
        if (ComPtr<IMFMediaError> err; SUCCEEDED(engine_->GetError(&err)) && err) code = err->GetErrorCode();
        Fail(code == MF_MEDIA_ENGINE_ERR_SRC_NOT_SUPPORTED
                 ? L"This video format isn't supported. A codec from the Microsoft Store may be needed (HEVC, VP9, AV1…)."
             : code == MF_MEDIA_ENGINE_ERR_DECODE ? L"The video couldn't be decoded."
                                                  : L"Couldn't play this video.");
        return;
    }
    default: break;
    }
    invalidate_();   // đang phát / tạm dừng / hết / thời gian đổi: vẽ lại thanh điều khiển
}

void MediaPreview::CreateVideoTexture() {
    texture_.Reset();
    bitmap_.Reset();
    if (!device_ || !videoW_ || !videoH_) return;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = videoW_;
    desc.Height = videoH_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &texture_))) Fail(L"Couldn't create the video surface.");
}

void MediaPreview::OnVideoTick() {
    if (!engine_ || !texture_ || failed_) return;
    LONGLONG pts = 0;
    if (engine_->OnVideoStreamTick(&pts) != S_OK) return;   // chưa có khung mới
    const MFVideoNormalizedRect src{0, 0, 1, 1};
    const RECT dst{0, 0, static_cast<LONG>(videoW_), static_cast<LONG>(videoH_)};
    const MFARGB black{0, 0, 0, 255};
    if (SUCCEEDED(engine_->TransferVideoFrame(texture_.Get(), &src, &dst, &black))) {
        haveFrame_ = true;
        invalidate_();
    }
}

void MediaPreview::ScheduleAnimation(UINT delayMs) {
    if (!msgWnd_) return;
    SetTimer(msgWnd_, kAnimTimer, std::max<UINT>(USER_TIMER_MINIMUM, delayMs), nullptr);
    animTimerArmed_ = true;
}

void MediaPreview::OnAnimationTick() {
    KillTimer(msgWnd_, kAnimTimer);
    animTimerArmed_ = false;
    if (!anim_ || !animPlaying_) return;
    UINT delay = 100;
    {
        std::lock_guard lock(anim_->mutex);
        const size_t n = anim_->frames.size();
        if (n == 0) return;   // chờ khung đầu (kMsgAnimProgress lên lịch lại)
        if (n == 1 && anim_->done) return;   // ảnh tĩnh
        size_t next = animFrame_ + 1;
        if (next >= n) {
            if (!anim_->done) {   // khung sau chưa giải mã xong: chờ một chút
                ScheduleAnimation(30);
                return;
            }
            next = 0;   // phát vòng
        }
        animFrame_ = next;
        delay = anim_->delays[next];
    }
    frameDirty_ = true;
    invalidate_();
    ScheduleAnimation(delay);
}

void MediaPreview::TogglePause() {
    if (failed_) return;
    if (engine_) {
        if (engine_->IsEnded()) {
            engine_->SetCurrentTime(0);
            engine_->Play();
        } else if (engine_->IsPaused()) {
            engine_->Play();
        } else {
            engine_->Pause();
        }
    } else if (anim_) {
        animPlaying_ = !animPlaying_;
        KillTimer(msgWnd_, kAnimTimer);
        animTimerArmed_ = false;
        if (animPlaying_) ScheduleAnimation(0);
    }
    invalidate_();
}

void MediaPreview::SeekTo(double fraction) {
    if (!engine_ || failed_) return;
    const double d = engine_->GetDuration();
    if (!(d > 0) || d == std::numeric_limits<double>::infinity()) return;
    engine_->SetCurrentTime(std::clamp(fraction, 0.0, 1.0) * d);
    invalidate_();
}

void MediaPreview::ToggleMute() {
    if (!engine_) return;
    engine_->SetMuted(!engine_->GetMuted());
    invalidate_();
}

MediaPreview::State MediaPreview::GetState() const {
    State s;
    s.failed = failed_;
    s.error = error_;
    if (engine_) {
        s.loading = !failed_ && !haveFrame_ && !audioOnly_;
        s.playing = !engine_->IsPaused() && !engine_->IsEnded();
        s.muted = engine_->GetMuted() != FALSE;
        s.hasVideo = !audioOnly_;
        s.position = engine_->GetCurrentTime();
        const double d = engine_->GetDuration();
        s.duration = d > 0 && d != std::numeric_limits<double>::infinity() ? d : 0;
    } else if (anim_) {
        std::lock_guard lock(anim_->mutex);
        s.frameCount = anim_->frames.size();
        s.allFrames = anim_->done;
        s.frame = animFrame_;
        s.loading = !failed_ && s.frameCount == 0;
        s.playing = animPlaying_ && !(anim_->done && s.frameCount <= 1);
    }
    return s;
}

ID2D1Bitmap* MediaPreview::Frame(ID2D1DeviceContext* dc, uint64_t deviceGeneration) {
    if (kind_ == Kind::None || failed_ || !dc) return nullptr;
    if (deviceGeneration != deviceGeneration_) {   // mất thiết bị: texture / bitmap cũ không dùng được nữa
        Stop();
        return nullptr;
    }
    if (bitmapDc_ != dc) {
        bitmap_.Reset();
        bitmapDc_ = dc;
    }
    if (engine_) {
        if (!texture_ || !haveFrame_) return nullptr;
        if (!bitmap_) {
            ComPtr<IDXGISurface> surface;
            ComPtr<ID2D1Bitmap1> bmp;
            const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            if (FAILED(texture_.As(&surface)) || FAILED(dc->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bmp)))
                return nullptr;
            bitmap_ = bmp;
        }
        return bitmap_.Get();
    }
    if (anim_) {
        std::lock_guard lock(anim_->mutex);
        if (anim_->frames.empty()) return nullptr;
        const Bitmap& f = anim_->frames[std::min(animFrame_, anim_->frames.size() - 1)];
        if (bitmap_) {
            const D2D1_SIZE_U size = bitmap_->GetPixelSize();
            if (size.width != f.width || size.height != f.height) bitmap_.Reset();
        }
        if (!bitmap_) {
            const D2D1_BITMAP_PROPERTIES props =
                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (FAILED(dc->CreateBitmap(D2D1::SizeU(f.width, f.height), f.pixels.data(), f.stride, props, &bitmap_)))
                return nullptr;
        } else if (frameDirty_) {
            bitmap_->CopyFromMemory(nullptr, f.pixels.data(), f.stride);
        }
        frameDirty_ = false;
        return bitmap_.Get();
    }
    return nullptr;
}
