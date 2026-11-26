#include "D2DRenderer.h"

#include <shlwapi.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

bool D2DRenderer::Initialize(HWND hwnd, float dpi) {
    hwnd_ = hwnd;
    dpi_ = dpi;
    D2D1_FACTORY_OPTIONS options{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
                                 reinterpret_cast<void**>(factory_.GetAddressOf()))))
        return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
        return false;

    // Font biểu tượng: Segoe Fluent Icons (Windows 11), nếu không có thì Segoe MDL2 Assets (Windows 10).
    const wchar_t* iconFont = L"Segoe MDL2 Assets";
    {
        ComPtr<IDWriteFontCollection> fonts;
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(dwrite_->GetSystemFontCollection(fonts.GetAddressOf())) &&
            SUCCEEDED(fonts->FindFamilyName(L"Segoe Fluent Icons", &index, &exists)) && exists)
            iconFont = L"Segoe Fluent Icons";
    }

    struct Spec {
        float size;
        DWRITE_FONT_WEIGHT weight;
        DWRITE_TEXT_ALIGNMENT align;
        const wchar_t* family;
        bool wrap;   // nhiều dòng, căn trên
    };
    const Spec specs[kStyleCount] = {
        {13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, L"Segoe UI", false},    // Normal
        {13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, L"Segoe UI", false},   // Right
        {13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, L"Segoe UI", false},     // Center
        {13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, L"Segoe UI", false}, // Bold
        {12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, L"Segoe UI", false},    // Small
        {13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, L"Segoe UI", false},    // Path
        {10.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, iconFont, false},        // Icon
        {15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, iconFont, false},        // IconLarge
        {12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, L"Segoe UI", true},      // CenterWrap
        {12.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, L"Consolas", true},     // Mono
        {13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, L"Segoe UI", true},  // BoldWrap
    };
    for (int i = 0; i < kStyleCount; ++i) {
        if (FAILED(dwrite_->CreateTextFormat(specs[i].family, nullptr, specs[i].weight, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, specs[i].size, L"vi-VN",
                                             formats_[i].GetAddressOf())))
            return false;
        formats_[i]->SetTextAlignment(specs[i].align);
        formats_[i]->SetParagraphAlignment(specs[i].wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR
                                                         : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        formats_[i]->SetWordWrapping(specs[i].wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        if (i == 0) dwrite_->CreateEllipsisTrimmingSign(formats_[0].Get(), ellipsis_.GetAddressOf());
        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (static_cast<TextStyle>(i) == TextStyle::Path) {
            trimming.delimiter = L'\\';   // giữ nguyên đoạn sau dấu '\' cuối
            trimming.delimiterCount = 1;
        }
        formats_[i]->SetTrimming(&trimming, ellipsis_.Get());
    }

    RECT rc;
    GetClientRect(hwnd, &rc);
    width_ = static_cast<UINT>(rc.right - rc.left);
    height_ = static_cast<UINT>(rc.bottom - rc.top);
    return true;
}

bool D2DRenderer::CreateDevice() {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    // VIDEO_SUPPORT: Media Foundation giải mã video bằng GPU trên chính thiết bị này (MediaPreview). Driver không hỗ trợ
    // thì tạo lại không có cờ đó (video vẫn thử phát, có thể báo lỗi).
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, d3d_.GetAddressOf(), nullptr, nullptr);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, d3d_.GetAddressOf(), nullptr, nullptr);
    if (FAILED(hr))   // không có GPU phù hợp (máy ảo, Remote Desktop cũ): dùng WARP
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, d3d_.GetAddressOf(), nullptr, nullptr);
    if (FAILED(hr)) return false;

    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3d_.As(&dxgiDevice))) return false;
    if (FAILED(factory_->CreateDevice(dxgiDevice.Get(), device_.GetAddressOf()))) return false;
    if (FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.GetAddressOf()))) return false;

    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> dxgiFactory;
    dxgiDevice->GetAdapter(adapter.GetAddressOf());
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&dxgiFactory)))) return false;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width_ ? width_ : 1;
    desc.Height = height_ ? height_ : 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_NONE;
    hr = dxgiFactory->CreateSwapChainForHwnd(d3d_.Get(), hwnd_, &desc, nullptr, nullptr, swapChain_.GetAddressOf());
    if (FAILED(hr)) {
        desc.Scaling = DXGI_SCALING_STRETCH;   // một số driver cũ không hỗ trợ SCALING_NONE
        hr = dxgiFactory->CreateSwapChainForHwnd(d3d_.Get(), hwnd_, &desc, nullptr, nullptr, swapChain_.GetAddressOf());
    }
    if (FAILED(hr)) return false;
    dxgiFactory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    dc_->SetDpi(dpi_, dpi_);
    dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    dc_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), brush_.GetAddressOf());
    CreateTarget();
    ++generation_;
    return true;
}

void D2DRenderer::CreateTarget() {
    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&surface)))) return;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi_, dpi_);
    if (SUCCEEDED(dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, target_.GetAddressOf())))
        dc_->SetTarget(target_.Get());
}

void D2DRenderer::DiscardDevice() {
    if (dc_) dc_->SetTarget(nullptr);
    target_.Reset();
    brush_.Reset();
    swapChain_.Reset();
    dc_.Reset();
    device_.Reset();
    d3d_.Reset();
}

void D2DRenderer::Resize(UINT widthPx, UINT heightPx) {
    width_ = widthPx;
    height_ = heightPx;
    if (!swapChain_ || widthPx == 0 || heightPx == 0) return;
    dc_->SetTarget(nullptr);
    target_.Reset();
    if (FAILED(swapChain_->ResizeBuffers(0, widthPx, heightPx, DXGI_FORMAT_UNKNOWN, 0))) {
        DiscardDevice();
        return;
    }
    CreateTarget();
}

void D2DRenderer::SetDpi(float dpi) {
    dpi_ = dpi;
    if (dc_) dc_->SetDpi(dpi, dpi);
    if (swapChain_) Resize(width_, height_);   // tạo lại target với DPI mới
}

ID2D1DeviceContext* D2DRenderer::BeginFrame(const D2D1_COLOR_F& clear) {
    if (width_ == 0 || height_ == 0) return nullptr;
    if (!dc_ && !CreateDevice()) {
        DiscardDevice();
        return nullptr;
    }
    if (!target_) CreateTarget();
    if (!target_) return nullptr;
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->Clear(clear);
    return dc_.Get();
}

void D2DRenderer::EndFrame() {
    HRESULT hr = dc_->EndDraw();
    if (SUCCEEDED(hr)) hr = swapChain_->Present(1, 0);
    if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        DiscardDevice();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

ComPtr<ID2D1Bitmap> D2DRenderer::CreateBitmap(const Bitmap& b) {
    ComPtr<ID2D1Bitmap> out;
    if (!dc_ || b.width == 0 || b.height == 0) return out;
    const D2D1_BITMAP_PROPERTIES props =
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    dc_->CreateBitmap(D2D1::SizeU(b.width, b.height), b.pixels.data(), b.stride, props, out.GetAddressOf());
    return out;
}

IDWriteTextFormat* D2DRenderer::Format(TextStyle style) {
    return formats_[static_cast<int>(style)].Get();
}

void D2DRenderer::Fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& c) {
    brush_->SetColor(c);
    dc_->FillRectangle(r, brush_.Get());
}

void D2DRenderer::FillRounded(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c) {
    brush_->SetColor(c);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get());
}

void D2DRenderer::Stroke(const D2D1_RECT_F& r, const D2D1_COLOR_F& c, float width) {
    brush_->SetColor(c);
    const float h = width / 2;
    dc_->DrawRectangle(D2D1::RectF(r.left + h, r.top + h, r.right - h, r.bottom - h), brush_.Get(), width);
}

void D2DRenderer::Line(D2D1_POINT_2F a, D2D1_POINT_2F b, const D2D1_COLOR_F& c, float width) {
    brush_->SetColor(c);
    dc_->DrawLine(a, b, brush_.Get(), width);
}

void D2DRenderer::Text(std::wstring_view text, const D2D1_RECT_F& r, const D2D1_COLOR_F& c, TextStyle style) {
    if (text.empty() || r.right <= r.left) return;
    brush_->SetColor(c);
    dc_->DrawTextW(text.data(), static_cast<UINT32>(text.size()), Format(style), r, brush_.Get(),
                   D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float D2DRenderer::MeasureText(std::wstring_view text, TextStyle style) {
    if (text.empty()) return 0;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), Format(style), 100000.0f,
                                         100.0f, layout.GetAddressOf())))
        return 0;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

void D2DRenderer::PushClip(const D2D1_RECT_F& r) {
    dc_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
}

void D2DRenderer::PopClip() {
    dc_->PopAxisAlignedClip();
}

void D2DRenderer::DrawBitmap(ID2D1Bitmap* bitmap, const D2D1_RECT_F& r, float opacity) {
    if (bitmap) dc_->DrawBitmap(bitmap, r, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

ComPtr<IDWriteTextLayout> D2DRenderer::CreateTextLayout(std::wstring_view text, TextStyle style, float maxWidth) {
    ComPtr<IDWriteTextLayout> layout;
    if (!dwrite_ || FAILED(dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), Format(style),
                                                     std::max(1.0f, maxWidth), 1.0e7f, layout.GetAddressOf())))
        return nullptr;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    DWRITE_TRIMMING none{DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
    layout->SetTrimming(&none, nullptr);
    return layout;
}

void D2DRenderer::DrawTextLayout(IDWriteTextLayout* layout, D2D1_POINT_2F origin, const D2D1_COLOR_F& c) {
    if (!layout) return;
    brush_->SetColor(c);
    dc_->DrawTextLayout(origin, layout, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

ComPtr<ID2D1SvgDocument> D2DRenderer::CreateSvg(const std::string& bytes) {
    ComPtr<ID2D1DeviceContext5> dc5;
    if (!dc_ || bytes.empty() || FAILED(dc_.As(&dc5))) return nullptr;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(bytes.data()), static_cast<UINT>(bytes.size())));
    if (!stream) return nullptr;
    ComPtr<ID2D1SvgDocument> doc;
    if (FAILED(dc5->CreateSvgDocument(stream.Get(), D2D1::SizeF(100, 100), doc.GetAddressOf()))) return nullptr;
    return doc;
}

void D2DRenderer::DrawSvg(ID2D1SvgDocument* doc, const D2D1_RECT_F& box) {
    ComPtr<ID2D1DeviceContext5> dc5;
    if (!doc || FAILED(dc_.As(&dc5))) return;
    const float boxW = box.right - box.left, boxH = box.bottom - box.top;
    if (boxW <= 0 || boxH <= 0) return;

    // Kích thước gốc: viewBox, nếu không có thì width/height (px) của thẻ <svg>.
    ComPtr<ID2D1SvgElement> root;
    doc->GetRoot(root.GetAddressOf());
    float w = 0, h = 0;
    bool hasViewBox = false;
    if (root) {
        D2D1_SVG_VIEWBOX vb{};
        if (SUCCEEDED(root->GetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &vb, sizeof(vb))) &&
            vb.width > 0 && vb.height > 0) {
            w = vb.width;
            h = vb.height;
            hasViewBox = true;
        } else {
            D2D1_SVG_LENGTH lw{}, lh{};
            if (SUCCEEDED(root->GetAttributeValue(L"width", D2D1_SVG_ATTRIBUTE_POD_TYPE_LENGTH, &lw, sizeof(lw))) &&
                SUCCEEDED(root->GetAttributeValue(L"height", D2D1_SVG_ATTRIBUTE_POD_TYPE_LENGTH, &lh, sizeof(lh))) &&
                lw.units == D2D1_SVG_LENGTH_UNITS_NUMBER && lh.units == D2D1_SVG_LENGTH_UNITS_NUMBER) {
                w = lw.value;
                h = lh.value;
            }
        }
    }
    if (w <= 0 || h <= 0) {
        w = boxW;
        h = boxH;
    }
    const float s = std::min(boxW / w, boxH / h);
    const float x = box.left + (boxW - w * s) / 2, y = box.top + (boxH - h * s) / 2;

    D2D1_MATRIX_3X2_F old;
    dc_->GetTransform(&old);
    if (hasViewBox) {
        // viewBox tự co giãn vào viewport: đặt viewport đúng cỡ hiển thị (nét vẽ sắc ở mọi tỉ lệ).
        doc->SetViewportSize(D2D1::SizeF(w * s, h * s));
        dc_->SetTransform(D2D1::Matrix3x2F::Translation(x, y) * old);
    } else {
        doc->SetViewportSize(D2D1::SizeF(w, h));
        dc_->SetTransform(D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(x, y) * old);
    }
    dc5->DrawSvgDocument(doc);
    dc_->SetTransform(old);
}
