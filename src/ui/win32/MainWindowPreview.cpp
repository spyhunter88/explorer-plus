// MainWindow: panel xem trước — nạp văn bản / SVG, phát media, chọn và copy văn bản.

#include "MainWindow.h"

#include <commctrl.h>
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <ctime>
#include <iterator>
#include <cmath>
#include <cwctype>

#include "ConflictDialog.h"
#include "DeviceEject.h"
#include "DragDrop.h"
#include "Format.h"
#include "Archive.h"
#include "DropPolicy.h"
#include "FileNames.h"
#include "JumpList.h"
#include "RecentFilter.h"
#include "Selection.h"
#include "SettingsDialog.h"
#include "ShellIntegration.h"
#include "win32/Win32Util.h"
#include "MainWindowInternal.h"

using namespace mainwindow;

namespace {

constexpr size_t kPreviewTextBytes = 32 * 1024;
constexpr size_t kPreviewTextLines = 400;
constexpr size_t kPreviewSvgBytes = 4 * 1024 * 1024;   // SVG lớn hơn: không vẽ (chỉ icon)

// Đọc phần đầu file để xem trước: UTF-16 (có BOM), UTF-8, hoặc mã ANSI của hệ thống.
// binary = true nếu có byte 0 (không phải văn bản). Chỉ đọc tối đa kPreviewTextBytes / kPreviewTextLines dòng
// đầu nên file lớn cỡ nào cũng tốn như nhau; truncated = true nếu file còn nội dung không được hiện.
void ReadTextPreview(const Path& path, std::wstring& text, bool& binary, bool& truncated, uint64_t& fileSize) {
    binary = false;
    truncated = false;
    fileSize = 0;
    win32::UniqueHandle file(CreateFileW(win32::ToNativePath(path).c_str(), GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.Valid()) {
        binary = true;
        return;
    }
    std::string bytes(kPreviewTextBytes, '\0');
    DWORD read = 0;
    if (!ReadFile(file.Get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) read = 0;
    bytes.resize(read);
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file.Get(), &size)) fileSize = static_cast<uint64_t>(size.QuadPart);
    truncated = fileSize > read;

    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) {
        text.assign(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / sizeof(wchar_t));
    } else {
        if (bytes.find('\0') != std::string::npos) {
            binary = true;
            return;
        }
        size_t start = 0;
        if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) start = 3;
        const char* p = bytes.data() + start;
        const int len = static_cast<int>(bytes.size() - start);
        // Phần cuối có thể cắt giữa một ký tự UTF-8: thử bỏ tối đa 3 byte cuối.
        int n = 0;
        int used = len;
        for (int trim = 0; trim <= 3 && trim <= len; ++trim) {
            used = len - trim;
            n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, used, nullptr, 0);
            if (n > 0 || used == 0) break;
        }
        const UINT codePage = n > 0 || used == 0 ? CP_UTF8 : CP_ACP;
        if (codePage == CP_ACP) used = len;
        n = MultiByteToWideChar(codePage, 0, p, used, nullptr, 0);
        text.resize(static_cast<size_t>(n));
        MultiByteToWideChar(codePage, 0, p, used, text.data(), n);
    }
    // Giới hạn số dòng để vẽ nhanh; tab → 4 khoảng trắng.
    std::wstring out;
    size_t lines = 0;
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n' && ++lines >= kPreviewTextLines) {
            truncated = true;
            break;
        }
        if (c == L'\t') out += L"    ";
        else out.push_back(c);
    }
    text = std::move(out);
}

} // namespace

void MainWindow::LoadPreviewText(const Path& path) {
    previewText_ = PreviewText{path};
    ResetPreviewTextView();
    runner_->Post(fs_.IoDomain(path), [this, path] {
        std::wstring text;
        bool binary = false, truncated = false;
        uint64_t size = 0;
        ReadTextPreview(path, text, binary, truncated, size);
        host_.PostToUI([this, path, text = std::move(text), binary, truncated, size]() mutable {
            if (!previewText_ || !(previewText_->path == path)) return;   // đã chuyển sang mục khác
            previewText_->loading = false;
            previewText_->binary = binary;
            previewText_->truncated = truncated;
            previewText_->fileSize = size;
            previewText_->text = std::move(text);
            ResetPreviewTextView();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    });
}

void MainWindow::LoadPreviewSvg(const Path& path) {
    previewSvg_ = PreviewSvg{path};
    runner_->Post(fs_.IoDomain(path), [this, path] {
        std::string bytes;
        win32::UniqueHandle file(CreateFileW(win32::ToNativePath(path).c_str(), GENERIC_READ,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                             OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        LARGE_INTEGER size{};
        if (file.Valid() && GetFileSizeEx(file.Get(), &size) && size.QuadPart > 0 &&
            static_cast<uint64_t>(size.QuadPart) <= kPreviewSvgBytes) {
            bytes.resize(static_cast<size_t>(size.QuadPart));
            DWORD read = 0;
            if (!ReadFile(file.Get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) read = 0;
            bytes.resize(read);
        }
        host_.PostToUI([this, path, bytes = std::move(bytes)]() mutable {
            if (!previewSvg_ || !(previewSvg_->path == path)) return;
            previewSvg_->loading = false;
            previewSvg_->failed = bytes.empty();
            previewSvg_->bytes = std::move(bytes);
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    });
}

void MainWindow::StartPreviewMedia() {
    if (previewMediaPath_.Empty() || previewMediaKind_ == MediaPreview::Kind::None) return;
    if (!media_) media_ = std::make_unique<MediaPreview>([this] { InvalidateRect(hwnd_, nullptr, FALSE); });
    media_->Start(previewMediaPath_, previewMediaKind_, renderer_.D3DDevice(), renderer_.DeviceGeneration());
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SeekPreviewMedia(float x) {
    if (!media_ || previewSeek_.right <= previewSeek_.left) return;
    media_->SeekTo((x - previewSeek_.left) / (previewSeek_.right - previewSeek_.left));
}

void MainWindow::ResetPreviewTextView() {
    previewLayout_.Reset();
    previewLayoutW_ = 0;
    previewScroll_ = previewMaxScroll_ = 0;
    previewSelAnchor_ = previewSelCaret_ = 0;
    previewSelecting_ = false;
    previewFocus_ = false;
}

std::optional<UINT32> MainWindow::PreviewTextPosAt(float x, float y) const {
    if (!previewLayout_) return std::nullopt;
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m{};
    if (FAILED(previewLayout_->HitTestPoint(x - previewTextOrigin_.x, y - previewTextOrigin_.y, &trailing, &inside, &m)))
        return std::nullopt;
    return m.textPosition + (trailing ? m.length : 0);
}

void MainWindow::PreviewSelectWordAt(float x, float y) {
    if (!previewText_) return;
    const auto pos = PreviewTextPosAt(x, y);
    if (!pos) return;
    const std::wstring& t = previewText_->text;
    auto word = [](wchar_t c) { return std::iswalnum(c) || c == L'_'; };
    size_t a = std::min<size_t>(*pos, t.size()), b = a;
    if (a < t.size() && !word(t[a]) && a > 0 && word(t[a - 1])) --a, --b;   // bấm ngay sau một từ
    if (a < t.size() && word(t[a])) {
        while (a > 0 && word(t[a - 1])) --a;
        while (b < t.size() && word(t[b])) ++b;
    } else if (b < t.size()) {
        ++b;   // ký tự đơn (dấu, khoảng trắng)
    }
    previewSelAnchor_ = static_cast<UINT32>(a);
    previewSelCaret_ = static_cast<UINT32>(b);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::CopyPreviewText(bool all) {
    if (!previewText_) return;
    const std::wstring& t = previewText_->text;
    size_t a = std::min(previewSelAnchor_, previewSelCaret_), b = std::max(previewSelAnchor_, previewSelCaret_);
    if (all) a = 0, b = t.size();
    b = std::min(b, t.size());
    if (a >= b) return;
    // Văn bản xem trước dùng '\n'; clipboard của Windows dùng "\r\n".
    std::wstring out;
    out.reserve(b - a + 64);
    for (size_t i = a; i < b; ++i) {
        if (t[i] == L'\n') out += L'\r';
        out += t[i];
    }
    SetClipboardText(hwnd_, out);
}

void MainWindow::ScrollPreviewText(float dy) {
    const float next = std::clamp(previewScroll_ + dy, 0.0f, previewMaxScroll_);
    if (next == previewScroll_) return;
    previewScroll_ = next;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ShowPreviewTextMenu(POINT screen) {
    if (!previewText_) return;
    enum : UINT { kCopy = 1, kSelectAll, kCopyAll };
    const bool hasSel = previewSelAnchor_ != previewSelCaret_;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (hasSel ? 0 : MF_GRAYED), kCopy, L"Copy\tCtrl+C");
    AppendMenuW(menu, MF_STRING, kSelectAll, L"Select all\tCtrl+A");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCopyAll, previewText_->truncated ? L"Copy shown text" : L"Copy all text");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    switch (cmd) {
    case kCopy: CopyPreviewText(false); break;
    case kSelectAll:
        previewSelAnchor_ = 0;
        previewSelCaret_ = static_cast<UINT32>(previewText_->text.size());
        previewFocus_ = true;
        break;
    case kCopyAll: CopyPreviewText(true); break;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

