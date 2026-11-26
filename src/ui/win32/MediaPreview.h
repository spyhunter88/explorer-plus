#pragma once
// Phát video và ảnh động (GIF, WebP) ngay trong panel xem trước. Chỉ chạy khi người dùng bấm nút Play:
// lúc chọn file, panel vẫn chỉ vẽ thumbnail của Shell (nhẹ), không giải mã gì thêm.
//
// Video: Media Foundation Media Engine ở chế độ frame-server, giải mã bằng GPU trên chính thiết bị D3D11 của
// D2DRenderer (IMFDXGIDeviceManager). Mỗi khung hình được TransferVideoFrame vào một texture BGRA; Direct2D vẽ
// texture đó như một bitmap (không chép qua CPU). Có tiếng; định dạng phụ thuộc codec cài trên máy
// (MP4/H.264, MOV, WMV, AVI có sẵn; HEVC, VP9/WebM, MKV... cần extension của Microsoft Store tuỳ bản Windows).
//
// Ảnh động: WIC giải mã từng khung trên một luồng riêng. GIF được ghép khung theo chuẩn (vị trí, kiểu xoá
// khung trước); WebP (codec "WebP Image Extension") trả về khung đã ghép sẵn kèm thời lượng /ANMF/FrameDuration.
// Khung đã giải mã được phát ngay trong lúc các khung sau còn đang giải mã. Khung lớn được thu nhỏ
// (≤ 1024 px) và tổng bộ nhớ có giới hạn.
//
// Thông báo từ luồng Media Foundation / luồng giải mã về UI thread đi qua một cửa sổ message-only riêng
// (kèm số phiên, nên thông báo muộn của file trước bị bỏ). Gọi mọi hàm public trên UI thread.
#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include "model/Path.h"
struct IMFMediaEngine;
struct IMFDXGIDeviceManager;
class MediaPreview {
public:
    enum class Kind { None, Video, Animation };
    // Theo đuôi file. Animation: .gif, .webp (file chỉ có một khung thì phát xong là đứng yên).
    static Kind KindFor(std::string_view fileName);
    struct State {
        bool         loading = false;   // chưa có khung hình đầu tiên
        bool         playing = false;
        bool         failed = false;
        bool         muted = false;
        bool         hasVideo = true;   // video chỉ có tiếng: false
        double       position = 0, duration = 0;   // giây (video); duration = 0: chưa biết
        size_t       frame = 0, frameCount = 0;    // ảnh động: khung đang hiện / số khung đã giải mã
        bool         allFrames = false;            // ảnh động: đã giải mã xong mọi khung
        std::wstring error;
    };
    // invalidate: vẽ lại cửa sổ (có khung hình mới, đổi trạng thái).
    explicit MediaPreview(std::function<void()> invalidate);
    ~MediaPreview();
    MediaPreview(const MediaPreview&) = delete;
    MediaPreview& operator=(const MediaPreview&) = delete;
    bool  IsOpen() const { return kind_ != Kind::None; }
    bool  IsOpen(const Path& p) const { return kind_ != Kind::None && path_ == p; }
    Kind  CurrentKind() const { return kind_; }
    const Path& CurrentPath() const { return path_; }
    // Mở và phát ngay. device: thiết bị D3D11 của renderer (video); deviceGeneration: D2DRenderer::DeviceGeneration.
    void Start(const Path& path, Kind kind, ID3D11Device* device, uint64_t deviceGeneration);
    void Stop();
    void TogglePause();
    void SeekTo(double fraction);   // 0..1
    void ToggleMute();
    State GetState() const;
    // Khung hình hiện tại cho Direct2D. nullptr: chưa có. Thiết bị đã đổi (mất thiết bị) → dừng phát.
    // Gọi giữa BeginFrame / EndFrame.
    ID2D1Bitmap* Frame(ID2D1DeviceContext* dc, uint64_t deviceGeneration);
private:
    struct Animation;
    class EngineNotify;
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static void DecodeAnimation(const std::shared_ptr<Animation>& anim, const std::wstring& file);   // luồng riêng
    void OnEngineEvent(DWORD event);
    void OnVideoTick();
    void OnAnimationTick();
    void ScheduleAnimation(UINT delayMs);
    void CreateVideoTexture();
    void Fail(std::wstring message);
    std::function<void()> invalidate_;
    HWND     msgWnd_ = nullptr;
    Kind     kind_ = Kind::None;
    Path     path_;
    uint64_t session_ = 0;            // tăng mỗi lần Start: bỏ thông báo của phiên cũ
    uint64_t deviceGeneration_ = 0;
    bool     failed_ = false;
    std::wstring error_;
    bool     mfStarted_ = false;
    // Video.
    Microsoft::WRL::ComPtr<ID3D11Device>         device_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    Microsoft::WRL::ComPtr<IMFMediaEngine>       engine_;
    Microsoft::WRL::ComPtr<EngineNotify>         notify_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>      texture_;
    UINT     videoW_ = 0, videoH_ = 0;
    bool     haveFrame_ = false;
    bool     audioOnly_ = false;
    // Ảnh động.
    std::shared_ptr<Animation> anim_;
    std::thread                animThread_;
    size_t                     animFrame_ = 0;
    bool                       animPlaying_ = false;
    bool                       animTimerArmed_ = false;
    bool                       frameDirty_ = false;
    // Bitmap Direct2D đang vẽ (texture video, hoặc khung ảnh động).
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_;
    ID2D1DeviceContext*                 bitmapDc_ = nullptr;
};
