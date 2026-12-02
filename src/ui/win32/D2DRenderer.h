#pragma once
// Direct2D trên swap chain DXGI flip model. Xem docs/ARCHITECTURE.md §11.
// Mọi toạ độ vẽ tính bằng DIP; renderer tự xử lý DPI.
// Mất thiết bị (driver reset, đổi GPU...) → tạo lại ở frame sau; DeviceGeneration() tăng để
// các cache bitmap GPU biết phải tạo lại.

#include <windows.h>

#include <d2d1_1.h>
#include <d2d1_3.h>   // ID2D1SvgDocument (Windows 10 1703+)
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <string>
#include <string_view>

#include "model/Bitmap.h"

// Path: cắt ở giữa, luôn giữ phần sau dấu gạch chéo ngược cuối cùng ("C:\Users\…\Tài liệu").
// Icon / IconLarge: glyph của Segoe Fluent Icons (Win11) / Segoe MDL2 Assets (Win10), căn giữa.
// CenterWrap / Mono / BoldWrap: nhiều dòng, căn trên (tên ở chế độ biểu tượng lớn, xem trước văn bản).
enum class TextStyle { Normal, Right, Center, Bold, Small, Path, Icon, IconLarge, CenterWrap, Mono, BoldWrap };
inline constexpr int kStyleCount = 11;

// Glyph dùng chung (cùng mã trong Segoe Fluent Icons và Segoe MDL2 Assets).
namespace Glyph {
inline constexpr wchar_t Back[] = L"\uE72B";
inline constexpr wchar_t Forward[] = L"\uE72A";
inline constexpr wchar_t Up[] = L"\uE74A";
inline constexpr wchar_t Refresh[] = L"\uE72C";
inline constexpr wchar_t Minimize[] = L"\uE921";
inline constexpr wchar_t Maximize[] = L"\uE922";
inline constexpr wchar_t Restore[] = L"\uE923";
inline constexpr wchar_t Close[] = L"\uE8BB";
inline constexpr wchar_t Add[] = L"\uE710";
inline constexpr wchar_t OpenPane[] = L"\uE8A0";
inline constexpr wchar_t ClosePane[] = L"\uE89F";
inline constexpr wchar_t Pin[] = L"\uE718";
inline constexpr wchar_t NewFolder[] = L"\uE8F4";
inline constexpr wchar_t Cut[] = L"\uE8C6";
inline constexpr wchar_t Copy[] = L"\uE8C8";
inline constexpr wchar_t Paste[] = L"\uE77F";
inline constexpr wchar_t Rename[] = L"\uE8AC";
inline constexpr wchar_t Delete[] = L"\uE74D";
inline constexpr wchar_t View[] = L"\uE8FD";
inline constexpr wchar_t Hidden[] = L"\uE7B3";
inline constexpr wchar_t Extension[] = L"\uE8A5";
inline constexpr wchar_t Preview[] = L"\uE8A1";
inline constexpr wchar_t ChevronDown[] = L"\uE70D";
inline constexpr wchar_t ChevronRight[] = L"\uE76C";
inline constexpr wchar_t ChevronLeft[] = L"\uE76B";
inline constexpr wchar_t ViewDetails[] = L"\uE8FD";
inline constexpr wchar_t ViewList[] = L"\uEA37";
inline constexpr wchar_t ViewSmallIcons[] = L"\uE80A";
inline constexpr wchar_t ViewLargeIcons[] = L"\uE8B9";
inline constexpr wchar_t Settings[] = L"\uE713";
inline constexpr wchar_t Search[] = L"\uE721";
// Menu g\u1ECDn (ki\u1EC3u Windows 11).
inline constexpr wchar_t Share[] = L"\uE72D";
inline constexpr wchar_t OpenFile[] = L"\uE8E5";
inline constexpr wchar_t OpenWith[] = L"\uE7AC";
inline constexpr wchar_t NewTab[] = L"\uE737";
inline constexpr wchar_t Unpin[] = L"\uE77A";
inline constexpr wchar_t Star[] = L"\uE734";
inline constexpr wchar_t Link[] = L"\uE71B";
inline constexpr wchar_t Terminal[] = L"\uE756";
inline constexpr wchar_t Info[] = L"\uE946";
inline constexpr wchar_t More[] = L"\uE712";
inline constexpr wchar_t FolderOpen[] = L"\uE838";
inline constexpr wchar_t Cancel[] = L"\uE711";
inline constexpr wchar_t Save[] = L"\uE74E";
inline constexpr wchar_t Zip[] = L"\uE7B8";       // Package
inline constexpr wchar_t Extract[] = L"\uE896";   // Download: lấy nội dung ra khỏi file nén
inline constexpr wchar_t Workspace[] = L"\uE7C4";   // TaskView: nhi\u1EC1u c\u1EEDa s\u1ED5 ch\u1ED3ng nhau
inline constexpr wchar_t JumpList[] = L"\uE8A7";    // OpenInNewWindow
} // namespace Glyph

class D2DRenderer {
public:
    bool Initialize(HWND hwnd, float dpi);
    void Resize(UINT widthPx, UINT heightPx);
    void SetDpi(float dpi);
    float Dpi() const { return dpi_; }

    // nullptr nếu chưa vẽ được (cửa sổ thu nhỏ, chưa có thiết bị).
    ID2D1DeviceContext* BeginFrame(const D2D1_COLOR_F& clear);
    void EndFrame();

    uint64_t DeviceGeneration() const { return generation_; }
    // Cho MediaPreview (video bằng GPU). nullptr khi chưa có thiết bị.
    ID3D11Device*       D3DDevice() const { return d3d_.Get(); }
    ID2D1DeviceContext* Context() const { return dc_.Get(); }
    Microsoft::WRL::ComPtr<ID2D1Bitmap> CreateBitmap(const Bitmap& bitmap);

    // Tiện ích vẽ (chỉ dùng giữa BeginFrame/EndFrame).
    void Fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& c);
    void FillRounded(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c);
    void Stroke(const D2D1_RECT_F& r, const D2D1_COLOR_F& c, float width = 1.0f);
    void Line(D2D1_POINT_2F a, D2D1_POINT_2F b, const D2D1_COLOR_F& c, float width = 1.0f);
    // Văn bản một dòng, căn giữa theo chiều dọc, cắt bằng "…".
    void Text(std::wstring_view text, const D2D1_RECT_F& r, const D2D1_COLOR_F& c, TextStyle style = TextStyle::Normal);
    float MeasureText(std::wstring_view text, TextStyle style);   // độ rộng (DIP) một dòng
    // opacity < 1: vẽ mờ (mục đang bị cắt — Ctrl+X).
    void DrawBitmap(ID2D1Bitmap* bitmap, const D2D1_RECT_F& r, float opacity = 1.0f);

    // Văn bản nhiều dòng giữ lại giữa các frame (xem trước văn bản: chọn chữ, cuộn). Không phụ thuộc thiết bị.
    Microsoft::WRL::ComPtr<IDWriteTextLayout> CreateTextLayout(std::wstring_view text, TextStyle style, float maxWidth);
    void DrawTextLayout(IDWriteTextLayout* layout, D2D1_POINT_2F origin, const D2D1_COLOR_F& c);

    // SVG bằng Direct2D (một tập con của SVG: không có <text>, CSS hạn chế). nullptr nếu hệ thống không hỗ trợ
    // hoặc nội dung lỗi. Tài liệu gắn với thiết bị hiện tại: tạo lại khi DeviceGeneration() đổi.
    // Chỉ gọi giữa BeginFrame/EndFrame.
    Microsoft::WRL::ComPtr<ID2D1SvgDocument> CreateSvg(const std::string& bytes);
    void DrawSvg(ID2D1SvgDocument* doc, const D2D1_RECT_F& box);   // co giãn giữ tỉ lệ, căn giữa trong box
    void PushClip(const D2D1_RECT_F& r);
    void PopClip();

private:
    bool CreateDevice();
    void CreateTarget();
    void DiscardDevice();
    IDWriteTextFormat* Format(TextStyle style);

    HWND  hwnd_ = nullptr;
    float dpi_ = 96.0f;
    UINT  width_ = 0, height_ = 0;
    uint64_t generation_ = 0;

    Microsoft::WRL::ComPtr<ID2D1Factory1>       factory_;
    Microsoft::WRL::ComPtr<IDWriteFactory>      dwrite_;
    Microsoft::WRL::ComPtr<ID3D11Device>        d3d_;
    Microsoft::WRL::ComPtr<ID2D1Device>         device_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext>  dc_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1>     swapChain_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1>        target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>   formats_[kStyleCount];
    Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis_;
};
