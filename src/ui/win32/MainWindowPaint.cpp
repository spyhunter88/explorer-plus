// Bố cục, vẽ và hit-test của MainWindow. Toạ độ tính bằng DIP.

#include "MainWindow.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "Format.h"
#include "win32/Win32Util.h"

namespace {

constexpr float kTitleH = 40;        // thanh tiêu đề chứa tab
constexpr float kToolbarH = 44;
constexpr float kCaptionW = 46;      // nút thu nhỏ / phóng to / đóng
constexpr float kPathH = 40;         // hàng điều hướng + đường dẫn
constexpr float kBannerH = 36;
constexpr float kHeaderH = 28;
constexpr float kStatusH = 24;
constexpr float kJobH = 32;
constexpr float kScrollW = 10;
constexpr float kIcon = 16;
constexpr float kLargeIcon = 64;
constexpr float kSidebarW = 232;
constexpr float kSideHeaderH = 34;
constexpr float kSideRowH = 30;
constexpr float kSideDriveH = 50;
constexpr float kPreviewW = 300;
constexpr float kMinColumn[3] = {80, 50, 70};
constexpr size_t kMaxJobRows = 4;

bool Contains(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

D2D1_RECT_F Inset(const D2D1_RECT_F& r, float dx, float dy) {
    return D2D1::RectF(r.left + dx, r.top + dy, r.right - dx, r.bottom - dy);
}

const D2D1_RECT_F kEmpty = D2D1::RectF(0, 0, 0, 0);

const wchar_t* ViewModeName(ViewMode m) {
    switch (m) {
    case ViewMode::Details: return L"Chi tiết";
    case ViewMode::List: return L"Danh sách";
    case ViewMode::SmallIcons: return L"Biểu tượng nhỏ";
    case ViewMode::LargeIcons: return L"Biểu tượng lớn";
    }
    return L"";
}

// Chỉ ảnh / video / PDF mới có thumbnail đáng xem trong lưới; loại khác dùng icon
// (thumbnail của Windows cho file văn bản thường là trang trắng hoặc ảnh lỗi ở cỡ nhỏ).
bool HasVisualThumbnail(std::string_view name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos) return false;
    std::string ext(name.substr(dot + 1));
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static const char* const kTypes[] = {"jpg", "jpeg", "png", "gif", "bmp", "webp", "heic", "heif", "tif", "tiff",
                                         "ico", "jfif", "avif", "raw", "cr2", "nef", "arw", "dng", "psd", "svg",
                                         "mp4", "mkv", "avi", "mov", "wmv", "webm", "m4v", "mpg", "mpeg", "3gp",
                                         "pdf"};
    for (const char* t : kTypes)
        if (ext == t) return true;
    return false;
}

// Vẽ bitmap vừa khung, giữ tỉ lệ, căn giữa.
D2D1_RECT_F FitRect(ID2D1Bitmap* bmp, const D2D1_RECT_F& box) {
    const D2D1_SIZE_U s = bmp->GetPixelSize();
    if (s.width == 0 || s.height == 0) return box;
    const float bw = box.right - box.left, bh = box.bottom - box.top;
    const float scale = std::min(bw / static_cast<float>(s.width), bh / static_cast<float>(s.height));
    const float w = static_cast<float>(s.width) * scale, h = static_cast<float>(s.height) * scale;
    const float x = box.left + (bw - w) / 2, y = box.top + (bh - h) / 2;
    return D2D1::RectF(x, y, x + w, y + h);
}

} // namespace

// ---------------------------------------------------------------------------
// Sidebar
// ---------------------------------------------------------------------------

std::vector<MainWindow::SidebarItem> MainWindow::BuildSidebar() const {
    using Kind = SidebarItem::Kind;
    std::vector<SidebarItem> items;
    items.push_back({Kind::Header, L"Truy cập nhanh", {}, {}});
    for (const auto& p : places_) items.push_back({Kind::Place, win32::Widen(p.name), p.path, {}});
    for (const auto& p : pinned_) items.push_back({Kind::Pinned, TabTitle(p), p, {}});
    items.push_back({Kind::Header, L"Máy tính", {}, {}});
    for (const auto& d : drives_) items.push_back({Kind::Drive, win32::Widen(d.displayName), d.root, d});
    return items;
}

// ---------------------------------------------------------------------------
// Bố cục
// ---------------------------------------------------------------------------

void MainWindow::LayoutToolbar(float width) {
    tools_.clear();
    const TabState* tab = tabs_ ? ActiveTab() : nullptr;
    const bool hasSelection = tab && tab->view.snapshot && (!tab->selection.entries.empty() || tab->selection.focus);
    const bool canPaste = tab && !tab->currentPath.Empty() && IsClipboardFormatAvailable(CF_HDROP);
    const float top = commandBar_.top + 5, bottom = commandBar_.bottom - 5;

    auto widthOf = [&](const std::wstring& label, bool chevron) {
        return label.empty() ? 36.0f : 36.0f + renderer_.MeasureText(label, TextStyle::Normal) + (chevron ? 26.0f : 12.0f);
    };

    // Nhóm trái: thao tác với file.
    struct Spec {
        ToolCommand cmd;
        const wchar_t* glyph;
        const wchar_t* label;
        const wchar_t* tooltip;
        bool enabled;
    };
    const Spec left[] = {
        {ToolCommand::NewFolder, Glyph::NewFolder, L"Thư mục mới", L"Thư mục mới (F7)", tab && !tab->currentPath.Empty()},
        {ToolCommand::Cut, Glyph::Cut, L"", L"Cắt (Ctrl+X)", hasSelection},
        {ToolCommand::Copy, Glyph::Copy, L"", L"Copy (Ctrl+C)", hasSelection},
        {ToolCommand::Paste, Glyph::Paste, L"", L"Dán (Ctrl+V)", canPaste},
        {ToolCommand::Rename, Glyph::Rename, L"", L"Đổi tên (F2)", hasSelection},
        {ToolCommand::Delete, Glyph::Delete, L"", L"Xoá vào Thùng rác (Del)", hasSelection},
    };
    float x = 8;
    for (const Spec& s : left) {
        const float w = widthOf(s.label, false);
        tools_.push_back({s.cmd, D2D1::RectF(x, top, x + w, bottom), s.glyph, s.label, s.tooltip, false, s.enabled});
        x += w + 2;
        if (s.cmd == ToolCommand::NewFolder) x += 10;   // tách nhóm
    }

    // Nhóm phải: cách hiển thị (đặt từ phải sang trái).
    struct Toggle {
        ToolCommand cmd;
        const wchar_t* glyph;
        std::wstring label;
        const wchar_t* tooltip;
        bool toggled;
    };
    const Toggle right[] = {
        {ToolCommand::Preview, Glyph::Preview, L"Xem trước", L"Panel xem trước (Alt+P)", showPreview_},
        {ToolCommand::Hidden, Glyph::Hidden, L"File ẩn", L"Hiện file ẩn (Ctrl+H)", showHidden_},
        {ToolCommand::Extensions, Glyph::Extension, L"Đuôi file", L"Hiện đuôi file", showExtensions_},
        {ToolCommand::View, Glyph::View, ViewModeName(viewMode_), L"Kiểu xem", false},
    };
    float rx = width - 8;
    for (const Toggle& t : right) {
        const bool chevron = t.cmd == ToolCommand::View;
        const float w = widthOf(t.label, chevron);
        tools_.push_back({t.cmd, D2D1::RectF(rx - w, top, rx, bottom), t.glyph, t.label, t.tooltip, t.toggled, true});
        rx -= w + 4;
    }
}

void MainWindow::LayoutItems(PaneLayout& L, const TabState* tab) {
    L.mode = viewMode_;
    L.rowMajor = viewMode_ != ViewMode::List;
    const size_t n = tab ? tab->view.RowCount() : 0;
    const float left = L.list.left, right = L.list.right, top = L.list.top, bottom = L.list.bottom;
    const bool details = viewMode_ == ViewMode::Details;
    const float pad = details ? 0.0f : 6.0f;

    switch (viewMode_) {
    case ViewMode::Details: L.itemH = 24; break;
    case ViewMode::List: L.itemW = 240; L.itemH = 24; break;
    case ViewMode::SmallIcons: L.itemW = 200; L.itemH = 26; break;
    case ViewMode::LargeIcons: L.itemW = 112; L.itemH = 124; break;
    }
    L.itemsLeft = left + pad;

    auto ceilDiv = [](size_t a, size_t b) { return b ? (a + b - 1) / b : 0; };
    if (L.rowMajor) {
        auto compute = [&](float width) {
            L.perLine = details ? 1 : std::max<size_t>(1, static_cast<size_t>((width - 2 * pad) / L.itemW));
            L.lineCount = ceilDiv(n, L.perLine);
            L.visibleLines = std::max<size_t>(1, static_cast<size_t>((bottom - top) / L.itemH));
        };
        compute(right - left);
        L.hasScroll = L.lineCount > L.visibleLines;
        if (L.hasScroll) compute(right - left - kScrollW);
        L.itemsRight = right - (L.hasScroll ? kScrollW : 0);
        if (details) L.itemW = L.itemsRight - L.itemsLeft;
    } else {
        auto compute = [&](float height) {
            L.perLine = std::max<size_t>(1, static_cast<size_t>(height / L.itemH));
            L.lineCount = ceilDiv(n, L.perLine);
            L.visibleLines = std::max<size_t>(1, static_cast<size_t>((right - left - 2 * pad) / L.itemW));
        };
        compute(bottom - top);
        L.hasScroll = L.lineCount > L.visibleLines;
        if (L.hasScroll) compute(bottom - top - kScrollW);
        L.itemsRight = right;
    }

    const size_t maxTop = L.lineCount > L.visibleLines ? L.lineCount - L.visibleLines : 0;
    L.topLine = tab ? std::min<size_t>(tab->scrollTopRow, maxTop) : 0;
    if (L.hasScroll) {
        const float t = maxTop ? static_cast<float>(L.topLine) / static_cast<float>(maxTop) : 0;
        const float ratio = static_cast<float>(L.visibleLines) / static_cast<float>(L.lineCount);
        if (L.rowMajor) {
            L.scrollTrack = D2D1::RectF(right - kScrollW, top, right, bottom);
            const float trackH = bottom - top;
            const float thumbH = std::max(24.0f, trackH * ratio);
            const float y = top + (trackH - thumbH) * t;
            L.scrollThumb = D2D1::RectF(right - kScrollW + 2, y, right - 2, y + thumbH);
        } else {
            L.scrollTrack = D2D1::RectF(left, bottom - kScrollW, right, bottom);
            const float trackW = right - left;
            const float thumbW = std::max(24.0f, trackW * ratio);
            const float x = left + (trackW - thumbW) * t;
            L.scrollThumb = D2D1::RectF(x, bottom - kScrollW + 2, x + thumbW, bottom - 2);
        }
    } else {
        L.scrollTrack = L.scrollThumb = kEmpty;
    }

    // Cột (Chi tiết).
    float x = left + 8;
    for (int c = 0; c < 3; ++c) {
        L.colLeft[c] = x;
        x += colWidth_[c];
        L.colRight[c] = x;
    }
}

void MainWindow::ComputeLayout() {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float w = static_cast<float>(rc.right) / Scale();
    const float h = static_cast<float>(rc.bottom) / Scale();

    // --- Thanh tiêu đề ---
    titleBar_ = D2D1::RectF(0, 0, w, kTitleH);
    captionClose_ = D2D1::RectF(w - kCaptionW, 0, w, kTitleH);
    captionMax_ = D2D1::RectF(w - 2 * kCaptionW, 0, w - kCaptionW, kTitleH);
    captionMin_ = D2D1::RectF(w - 3 * kCaptionW, 0, w - 2 * kCaptionW, kTitleH);
    dualToggle_ = D2D1::RectF(captionMin_.left - 44, 6, captionMin_.left - 8, kTitleH - 6);
    const float tabsRightLimit = dualToggle_.left - 40;   // chừa chỗ để kéo cửa sổ

    // --- Toolbar ---
    commandBar_ = D2D1::RectF(0, kTitleH, w, kTitleH + kToolbarH);
    LayoutToolbar(w);

    // --- Thanh job ở đáy ---
    jobSnapshot_ = jobs_ ? jobs_->Snapshot() : std::vector<JobProgress>{};
    const size_t jobRows = std::min(jobSnapshot_.size(), kMaxJobRows);
    const float jobsTop = h - kJobH * static_cast<float>(jobRows);
    jobsArea_ = D2D1::RectF(0, jobsTop, w, h);
    jobLayout_.clear();
    for (size_t i = 0; i < jobRows; ++i) {
        JobLayout j;
        j.id = jobSnapshot_[i].id;
        j.row = D2D1::RectF(0, jobsTop + kJobH * static_cast<float>(i), w, jobsTop + kJobH * static_cast<float>(i + 1));
        j.cancel = D2D1::RectF(w - 38, j.row.top + 4, w - 8, j.row.bottom - 4);
        j.pause = D2D1::RectF(j.cancel.left - 34, j.cancel.top, j.cancel.left - 4, j.cancel.bottom);
        const float barW = std::min(240.0f, w * 0.25f);
        j.bar = D2D1::RectF(j.pause.left - 10 - barW, j.row.top + 13, j.pause.left - 10, j.row.top + 19);
        j.text = D2D1::RectF(12, j.row.top, j.bar.left - 12, j.row.bottom);
        jobLayout_.push_back(j);
    }

    // --- Sidebar ---
    const float bodyTop = commandBar_.bottom;
    sidebarArea_ = showSidebar_ ? D2D1::RectF(0, bodyTop, std::min(kSidebarW, w * 0.4f), jobsTop) : kEmpty;
    sidebarItems_ = BuildSidebar();
    sidebarRows_.clear();
    if (showSidebar_) {
        auto rowHeight = [](SidebarItem::Kind k) {
            return k == SidebarItem::Kind::Header ? kSideHeaderH : k == SidebarItem::Kind::Drive ? kSideDriveH : kSideRowH;
        };
        float contentH = 8;
        for (const auto& it : sidebarItems_) contentH += rowHeight(it.kind);
        const float maxScroll = std::max(0.0f, contentH - (sidebarArea_.bottom - sidebarArea_.top));
        sidebarScroll_ = std::clamp(sidebarScroll_, 0.0f, maxScroll);
        float y = sidebarArea_.top + 4 - sidebarScroll_;
        for (size_t i = 0; i < sidebarItems_.size(); ++i) {
            const float rowH = rowHeight(sidebarItems_[i].kind);
            sidebarRows_.push_back({i, D2D1::RectF(sidebarArea_.left + 6, y, sidebarArea_.right - 6, y + rowH)});
            y += rowH;
        }
    }

    // --- Panel xem trước ---
    previewArea_ = showPreview_ ? D2D1::RectF(w - std::min(kPreviewW, w * 0.35f), bodyTop, w, jobsTop) : kEmpty;

    // --- Panel ---
    const float panesLeft = showSidebar_ ? sidebarArea_.right + 1 : 0;
    const float panesRight = showPreview_ ? previewArea_.left - 1 : w;
    const float split = dualPane_ ? std::floor(panesLeft + (panesRight - panesLeft) / 2) : panesRight;
    for (int s = 0; s < 2; ++s) {
        const PaneSide side = static_cast<PaneSide>(s);
        PaneLayout& L = layout_[s];
        L.visible = s == 0 || dualPane_;
        if (!L.visible) {
            L = PaneLayout{};
            continue;
        }
        const float left = s == 0 ? panesLeft : split + 1;
        const float right = s == 0 ? split : panesRight;
        L.bounds = D2D1::RectF(left, bodyTop, right, jobsTop);

        // Vùng tab trên thanh tiêu đề nằm ngay trên panel của nó.
        const float stripLeft = s == 0 ? panesLeft + 6 : split + 4;
        const float stripRight = (s == 0 && dualPane_) ? split - 4 : tabsRightLimit;
        L.tabStrip = D2D1::RectF(stripLeft, 0, std::max(stripLeft, stripRight), kTitleH);

        // Hàng điều hướng: [←][→][↑] [ đường dẫn ] [⟳]
        float y = bodyTop;
        L.pathRow = D2D1::RectF(left, y, right, y + kPathH);
        const float by0 = y + 5, by1 = y + kPathH - 5;
        L.navBack = D2D1::RectF(left + 6, by0, left + 38, by1);
        L.navForward = D2D1::RectF(left + 40, by0, left + 72, by1);
        L.navUp = D2D1::RectF(left + 74, by0, left + 106, by1);
        L.navRefresh = D2D1::RectF(right - 40, by0, right - 8, by1);
        L.pathBox = D2D1::RectF(left + 112, by0, right - 46, by1);
        y += kPathH;

        const TabState* tab = ActiveTab(side);
        L.hasBanner = tab && BannerVisible(*tab);
        if (L.hasBanner) {
            L.banner = D2D1::RectF(left, y, right, y + kBannerH);
            y += kBannerH;
            L.bannerClose = D2D1::RectF(right - 104, L.banner.top + 6, right - 10, L.banner.bottom - 6);
            L.bannerParent = tab->lost ? D2D1::RectF(L.bannerClose.left - 150, L.bannerClose.top,
                                                     L.bannerClose.left - 8, L.bannerClose.bottom)
                                       : kEmpty;
        } else {
            L.banner = L.bannerClose = L.bannerParent = kEmpty;
        }

        if (viewMode_ == ViewMode::Details) {
            L.header = D2D1::RectF(left, y, right, y + kHeaderH);
            y += kHeaderH;
        } else {
            L.header = kEmpty;
            y += 4;
        }
        L.status = D2D1::RectF(left, jobsTop - kStatusH, right, jobsTop);
        L.list = D2D1::RectF(left, y, right, std::max(y, L.status.top));
        LayoutItems(L, tab);

        // Tab.
        L.tabRects.clear();
        if (tabs_) {
            const auto& tabs = tabs_->State().Pane(side).tabs;
            const float avail = L.tabStrip.right - L.tabStrip.left - 36;
            const float tabW = tabs.empty() ? 0 : std::clamp(avail / static_cast<float>(tabs.size()), 48.0f, 220.0f);
            float x = L.tabStrip.left;
            for (const auto& t : tabs) {
                PaneLayout::TabRect tr;
                tr.id = t.id;
                tr.rect = D2D1::RectF(x, 6, x + tabW - 2, kTitleH);
                const float mid = (tr.rect.top + tr.rect.bottom) / 2;
                tr.close = D2D1::RectF(tr.rect.right - 26, mid - 10, tr.rect.right - 6, mid + 10);
                L.tabRects.push_back(tr);
                x += tabW;
            }
            L.newTab = D2D1::RectF(x + 2, 8, x + 32, kTitleH - 4);
        }
    }
}

// ---------------------------------------------------------------------------
// Hình học lưới mục
// ---------------------------------------------------------------------------

D2D1_RECT_F MainWindow::ItemRect(PaneSide side, size_t index) const {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const long long line = static_cast<long long>(index / L.perLine) - static_cast<long long>(L.topLine);
    const float pos = static_cast<float>(index % L.perLine);
    float x, y;
    if (L.rowMajor) {
        x = L.itemsLeft + pos * L.itemW;
        y = L.list.top + static_cast<float>(line) * L.itemH;
    } else {
        x = L.itemsLeft + static_cast<float>(line) * L.itemW;
        y = L.list.top + pos * L.itemH;
    }
    return D2D1::RectF(x, y, x + L.itemW, y + L.itemH);
}

D2D1_RECT_F MainWindow::NameRect(PaneSide side, size_t index) const {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const D2D1_RECT_F r = ItemRect(side, index);
    switch (L.mode) {
    case ViewMode::Details:
        return D2D1::RectF(L.colLeft[0] + 26, r.top, std::min(L.colRight[0] - 4, L.itemsRight), r.bottom);
    case ViewMode::LargeIcons:
        return D2D1::RectF(r.left + 2, r.top + kLargeIcon + 10, r.right - 2, r.top + kLargeIcon + 34);
    default:
        return D2D1::RectF(r.left + 28, r.top, r.right - 4, r.bottom);
    }
}

std::optional<size_t> MainWindow::IndexAt(PaneSide side, float x, float y) const {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const TabState* tab = ActiveTab(side);
    if (!tab || !Contains(L.list, x, y) || x < L.itemsLeft || x >= L.itemsRight) return std::nullopt;
    size_t line, pos;
    if (L.rowMajor) {
        line = L.topLine + static_cast<size_t>((y - L.list.top) / L.itemH);
        pos = L.mode == ViewMode::Details ? 0 : static_cast<size_t>((x - L.itemsLeft) / L.itemW);
    } else {
        line = L.topLine + static_cast<size_t>((x - L.itemsLeft) / L.itemW);
        pos = static_cast<size_t>((y - L.list.top) / L.itemH);
    }
    if (pos >= L.perLine) return std::nullopt;
    const size_t index = line * L.perLine + pos;
    if (index >= tab->view.RowCount()) return std::nullopt;
    return index;
}

bool MainWindow::BannerVisible(const TabState& tab) const {
    if (tab.lost) return true;
    if (tab.loadState != LoadState::Error || !tab.lastError) return false;
    auto it = dismissedError_.find(tab.id);
    return it == dismissedError_.end() || it->second != tab.pendingGeneration;
}

std::wstring MainWindow::BannerText(const TabState& tab) const {
    // Câu ngắn (không kèm thông điệp dài của hệ thống) để vừa một dòng cạnh các nút.
    auto shortError = [](const FsError& e) {
        FsError copy = e;
        copy.nativeMessage.clear();
        return ErrorText(copy);
    };
    if (tab.lost) {
        std::wstring s = L"⚠  Thư mục này không còn truy cập được: " + shortError(tab.lost->error);
        if (tab.lost->parentStatus == ParentStatus::Missing) s += L". Thư mục cha cũng không còn.";
        return s;
    }
    if (tab.lastError) return L"⚠  Không mở được \"" + TabTitle(tab.lastError->path) + L"\": " + shortError(*tab.lastError);
    return {};
}

// ---------------------------------------------------------------------------
// Vẽ
// ---------------------------------------------------------------------------

void MainWindow::Paint() {
    if (!tabs_) return;
    ApplyPendingSelections();
    ComputeLayout();
    if (!renderer_.BeginFrame(theme_.background)) return;

    PaintTitleBar();
    PaintToolbar();
    PaintSidebar();
    PaintPane(PaneSide::Left);
    if (dualPane_) {
        PaintPane(PaneSide::Right);
        const float divider = layout_[1].bounds.left - 0.5f;
        renderer_.Line({divider, layout_[1].bounds.top}, {divider, layout_[1].bounds.bottom}, theme_.border);
    }
    PaintPreview();
    PaintJobs();
    PaintTooltip();

    renderer_.EndFrame();
    UpdateTimers();
}

void MainWindow::PaintTitleBar() {
    renderer_.Fill(titleBar_, theme_.chrome);
    // Phía trên sidebar: tên ứng dụng (vùng này dùng để kéo cửa sổ).
    if (showSidebar_)
        renderer_.Text(L"Dual File Manager", D2D1::RectF(16, 0, sidebarArea_.right - 8, titleBar_.bottom),
                       windowActive_ ? theme_.textDim : Rgb(0x9A9A9A, 0.6f), TextStyle::Small);

    // Đường kẻ ngăn thanh tab và phần bên dưới, chừa chỗ dưới tab đang mở để tab nối liền toolbar.
    std::vector<std::pair<float, float>> gaps;
    for (int s = 0; s < 2; ++s) {
        const PaneLayout& L = layout_[s];
        if (!L.visible) continue;
        const PaneState& pane = tabs_->State().Pane(static_cast<PaneSide>(s));
        if (pane.activeTab < L.tabRects.size())
            gaps.emplace_back(L.tabRects[pane.activeTab].rect.left, L.tabRects[pane.activeTab].rect.right);
    }
    std::sort(gaps.begin(), gaps.end());
    float x = 0;
    const float y = titleBar_.bottom - 0.5f;
    for (const auto& [a, b] : gaps) {
        if (a > x) renderer_.Line({x, y}, {a, y}, theme_.border);
        x = std::max(x, b);
    }
    if (x < titleBar_.right) renderer_.Line({x, y}, {titleBar_.right, y}, theme_.border);

    PaintTabs(PaneSide::Left);
    if (dualPane_) PaintTabs(PaneSide::Right);

    const D2D1_COLOR_F glyph = windowActive_ ? theme_.text : theme_.textDim;

    // Nút bật/tắt panel thứ hai.
    if (hover_.kind == HitKind::DualToggle) renderer_.FillRounded(dualToggle_, 4, theme_.hover);
    if (dualPane_) renderer_.FillRounded(Inset(dualToggle_, 2, 2), 4, theme_.hover);
    renderer_.Text(dualPane_ ? Glyph::ClosePane : Glyph::OpenPane, dualToggle_, glyph, TextStyle::Icon);

    // Nút thu nhỏ / phóng to / đóng (giống Windows 11).
    auto caption = [&](const D2D1_RECT_F& r, const wchar_t* g, HitKind kind, bool isClose) {
        const bool hovered = hover_.kind == kind;
        const bool pressed = hovered && captionPressed_ != 0;
        if (hovered) renderer_.Fill(r, isClose ? Rgb(0xC42B1C, pressed ? 0.85f : 1.0f) : theme_.hover);
        renderer_.Text(g, r, hovered && isClose ? Rgb(0xFFFFFF) : glyph, TextStyle::Icon);
    };
    caption(captionMin_, Glyph::Minimize, HitKind::CaptionMin, false);
    caption(captionMax_, IsZoomed(hwnd_) ? Glyph::Restore : Glyph::Maximize, HitKind::CaptionMax, false);
    caption(captionClose_, Glyph::Close, HitKind::CaptionClose, true);
}

void MainWindow::PaintTabs(PaneSide side) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const bool paneActive = ActiveSide() == side;
    const PaneState& pane = tabs_->State().Pane(side);

    renderer_.PushClip(D2D1::RectF(L.tabStrip.left, L.tabStrip.top, L.tabStrip.right, L.tabStrip.bottom + 1));
    for (size_t i = 0; i < L.tabRects.size(); ++i) {
        const auto& tr = L.tabRects[i];
        const TabState* t = tabs_->FindTab(tr.id);
        if (!t) continue;
        const bool isActive = i == pane.activeTab;
        const bool hovered = hover_.pane == side && (hover_.kind == HitKind::Tab || hover_.kind == HitKind::TabClose) &&
                             hover_.id == tr.id;
        if (isActive) {
            // Tab đang mở: cùng màu toolbar, có viền, phủ lên đường kẻ bên dưới.
            const D2D1_RECT_F body = D2D1::RectF(tr.rect.left, tr.rect.top, tr.rect.right, tr.rect.bottom + 8);
            renderer_.FillRounded(body, 7, theme_.border);
            renderer_.FillRounded(D2D1::RectF(body.left + 1, body.top + 1, body.right - 1, body.bottom), 6, theme_.pane);
            if (paneActive && dualPane_)
                renderer_.Fill(D2D1::RectF(tr.rect.left + 10, tr.rect.top + 1, tr.rect.right - 10, tr.rect.top + 3),
                               theme_.accent);
        } else {
            if (hovered) renderer_.FillRounded(Inset(tr.rect, 0, 3), 6, theme_.hover);
            if (i + 1 < L.tabRects.size() && i + 1 != pane.activeTab)
                renderer_.Line({tr.rect.right + 1, tr.rect.top + 9}, {tr.rect.right + 1, tr.rect.bottom - 9},
                               theme_.border);
        }

        if (ID2D1Bitmap* icon = icons_->Icon(win32::kIconClassFolder, Path("Folder"), Px(kIcon), renderer_)) {
            const float iy = (tr.rect.top + tr.rect.bottom - kIcon) / 2;
            renderer_.DrawBitmap(icon, D2D1::RectF(tr.rect.left + 10, iy, tr.rect.left + 10 + kIcon, iy + kIcon));
        }
        const Path& shown = t->currentPath.Empty() && t->pendingNav ? t->pendingNav->path : t->currentPath;
        std::wstring title = TabTitle(shown);
        if (t->loadState == LoadState::Loading) title = L"⋯ " + title;
        const float textRight = (isActive || hovered) ? tr.close.left - 2 : tr.rect.right - 8;
        renderer_.Text(title, D2D1::RectF(tr.rect.left + 32, tr.rect.top, textRight, tr.rect.bottom),
                       isActive && windowActive_ ? theme_.text : theme_.textDim);
        if (isActive || hovered) {
            if (hover_.kind == HitKind::TabClose && hover_.id == tr.id) renderer_.FillRounded(tr.close, 4, theme_.hover);
            renderer_.Text(Glyph::Close, tr.close, theme_.textDim, TextStyle::Icon);
        }
    }
    if (hover_.kind == HitKind::NewTab && hover_.pane == side) renderer_.FillRounded(L.newTab, 4, theme_.hover);
    renderer_.Text(Glyph::Add, L.newTab, theme_.textDim, TextStyle::Icon);
    renderer_.PopClip();
}

void MainWindow::PaintToolbar() {
    renderer_.Fill(commandBar_, theme_.pane);
    for (size_t i = 0; i < tools_.size(); ++i) {
        const ToolButton& b = tools_[i];
        const bool hovered = b.enabled && hover_.kind == HitKind::Toolbar && hover_.index == static_cast<size_t>(b.command);
        if (b.toggled) renderer_.FillRounded(b.rect, 5, theme_.selection);
        else if (hovered) renderer_.FillRounded(b.rect, 5, theme_.hover);
        if (b.toggled && hovered) renderer_.FillRounded(b.rect, 5, theme_.hover);

        const D2D1_COLOR_F color = b.enabled ? theme_.text : Rgb(0x9A9A9A, 0.55f);
        renderer_.Text(b.glyph, D2D1::RectF(b.rect.left, b.rect.top, b.rect.left + 36, b.rect.bottom), color,
                       TextStyle::IconLarge);
        if (!b.label.empty()) {
            const bool chevron = b.command == ToolCommand::View;
            renderer_.Text(b.label, D2D1::RectF(b.rect.left + 34, b.rect.top, b.rect.right - (chevron ? 22 : 6), b.rect.bottom),
                           color);
            if (chevron)
                renderer_.Text(Glyph::ChevronDown, D2D1::RectF(b.rect.right - 24, b.rect.top, b.rect.right - 4, b.rect.bottom),
                               theme_.textDim, TextStyle::Icon);
        }
    }
    renderer_.Line({commandBar_.left, commandBar_.bottom - 0.5f}, {commandBar_.right, commandBar_.bottom - 0.5f},
                   theme_.border);
}

void MainWindow::PaintTooltip() {
    if (hover_.kind != HitKind::Toolbar) return;
    for (const ToolButton& b : tools_) {
        if (static_cast<size_t>(b.command) != hover_.index || !b.label.empty()) continue;
        const float w = renderer_.MeasureText(b.tooltip, TextStyle::Small) + 16;
        const D2D1_RECT_F r = D2D1::RectF(b.rect.left, b.rect.bottom + 6, b.rect.left + w, b.rect.bottom + 30);
        renderer_.FillRounded(r, 4, theme_.border);
        renderer_.FillRounded(Inset(r, 1, 1), 3, theme_.chrome);
        renderer_.Text(b.tooltip, Inset(r, 8, 0), theme_.text, TextStyle::Small);
    }
}

void MainWindow::PaintSidebar() {
    if (!showSidebar_) return;
    renderer_.Fill(sidebarArea_, theme_.pane);
    renderer_.Line({sidebarArea_.right + 0.5f, sidebarArea_.top}, {sidebarArea_.right + 0.5f, sidebarArea_.bottom},
                   theme_.border);
    renderer_.PushClip(sidebarArea_);

    const TabState* active = ActiveTab();
    const Path current = active ? active->currentPath : Path();
    for (const SidebarRow& row : sidebarRows_) {
        if (row.rect.bottom < sidebarArea_.top || row.rect.top > sidebarArea_.bottom) continue;
        const SidebarItem& item = sidebarItems_[row.item];
        const D2D1_RECT_F& r = row.rect;

        if (item.kind == SidebarItem::Kind::Header) {
            renderer_.Text(item.label, D2D1::RectF(r.left + 10, r.top + 8, r.right, r.bottom), theme_.textDim,
                           TextStyle::Small);
            continue;
        }
        const bool selected = !current.Empty() && item.path == current;
        const bool hovered = hover_.kind == HitKind::Sidebar && hover_.index == row.item;
        if (selected) renderer_.FillRounded(r, 5, theme_.selection);
        else if (hovered) renderer_.FillRounded(r, 5, theme_.hover);

        const float iconTop = item.kind == SidebarItem::Kind::Drive ? r.top + 6 : r.top + (r.bottom - r.top - kIcon) / 2;
        const D2D1_RECT_F iconRect = D2D1::RectF(r.left + 10, iconTop, r.left + 10 + kIcon, iconTop + kIcon);
        if (ID2D1Bitmap* icon = icons_->Icon(0, item.path, Px(kIcon), renderer_)) renderer_.DrawBitmap(icon, iconRect);

        if (item.kind != SidebarItem::Kind::Drive) {
            renderer_.Text(item.label, D2D1::RectF(r.left + 36, r.top, r.right - 8, r.bottom), theme_.text);
            continue;
        }

        // Ổ đĩa: tên, thanh dung lượng, "x trống / y".
        const DriveInfo& d = item.drive;
        renderer_.Text(item.label, D2D1::RectF(r.left + 36, r.top + 2, r.right - 8, r.top + 22), theme_.text);
        if (d.ready && d.totalBytes > 0) {
            const D2D1_RECT_F bar = D2D1::RectF(r.left + 36, r.top + 26, r.right - 10, r.top + 30);
            const double used = 1.0 - static_cast<double>(d.freeBytes) / static_cast<double>(d.totalBytes);
            renderer_.FillRounded(bar, 2, theme_.progressTrack);
            D2D1_RECT_F fill = bar;
            fill.right = bar.left + (bar.right - bar.left) * static_cast<float>(std::clamp(used, 0.0, 1.0));
            renderer_.FillRounded(fill, 2, used > 0.9 ? theme_.error : theme_.accent);
            renderer_.Text(FormatSize(d.freeBytes) + L" trống / " + FormatSize(d.totalBytes),
                           D2D1::RectF(r.left + 36, r.top + 31, r.right - 8, r.bottom - 1), theme_.textDim,
                           TextStyle::Small);
        } else {
            renderer_.Text(L"Chưa sẵn sàng", D2D1::RectF(r.left + 36, r.top + 24, r.right - 8, r.bottom - 4),
                           theme_.textDim, TextStyle::Small);
        }
    }
    renderer_.PopClip();
}

void MainWindow::PaintPane(PaneSide side) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const bool paneActive = ActiveSide() == side;
    const TabState* tab = ActiveTab(side);

    // --- Hàng điều hướng ---
    renderer_.Fill(L.pathRow, theme_.pane);
    if (tab) {
        auto nav = [&](const D2D1_RECT_F& r, const wchar_t* g, HitKind kind, bool enabled) {
            if (enabled && hover_.kind == kind && hover_.pane == side) renderer_.FillRounded(r, 4, theme_.hover);
            renderer_.Text(g, r, enabled ? theme_.text : Rgb(0x9A9A9A, 0.55f), TextStyle::Icon);
        };
        nav(L.navBack, Glyph::Back, HitKind::NavBack, !tab->backStack.empty());
        nav(L.navForward, Glyph::Forward, HitKind::NavForward, !tab->forwardStack.empty());
        nav(L.navUp, Glyph::Up, HitKind::NavUp, tab->currentPath.Parent().has_value());
        nav(L.navRefresh, Glyph::Refresh, HitKind::NavRefresh, true);

        const bool hoverPath = hover_.kind == HitKind::PathBar && hover_.pane == side;
        renderer_.FillRounded(L.pathBox, 5, hoverPath ? theme_.hover : theme_.chrome);
        if (paneActive && dualPane_) renderer_.Stroke(L.pathBox, theme_.accent, 1.0f);
        renderer_.Text(DisplayPath(tab->currentPath),
                       D2D1::RectF(L.pathBox.left + 10, L.pathBox.top, L.pathBox.right - 10, L.pathBox.bottom),
                       paneActive ? theme_.text : theme_.textDim, TextStyle::Path);
    }

    // --- Thông báo lỗi / thư mục bị mất ---
    if (L.hasBanner && tab) {
        renderer_.Fill(L.banner, theme_.banner);
        renderer_.Text(BannerText(*tab),
                       D2D1::RectF(L.banner.left + 10, L.banner.top,
                                   (tab->lost ? L.bannerParent.left : L.bannerClose.left) - 8, L.banner.bottom),
                       theme_.bannerText);
        auto button = [&](const D2D1_RECT_F& r, const std::wstring& label, bool enabled, HitKind kind) {
            const bool hovered = enabled && hover_.kind == kind && hover_.pane == side;
            renderer_.FillRounded(r, 4, hovered ? theme_.hover : theme_.button);
            renderer_.Text(label, r, enabled ? theme_.text : theme_.textDim, TextStyle::Center);
        };
        if (tab->lost) {
            const ParentStatus ps = tab->lost->parentStatus;
            button(L.bannerParent, ps == ParentStatus::Checking ? L"Đang kiểm tra…" : L"Lên thư mục cha",
                   ps == ParentStatus::Available, HitKind::BannerParent);
            button(L.bannerClose, L"Đóng tab", tabs_->CanCloseTab(tab->id), HitKind::BannerClose);
        } else {
            button(L.bannerClose, L"Đóng", true, HitKind::BannerClose);
        }
    }

    // --- Header cột (chế độ Chi tiết) ---
    if (L.mode == ViewMode::Details) {
        renderer_.Fill(L.header, theme_.pane);
        if (tab) {
            renderer_.PushClip(D2D1::RectF(L.header.left, L.header.top, L.itemsRight, L.header.bottom));
            const SortSpec& s = tab->sort;
            const wchar_t* names[3] = {L"Tên", L"Kích thước", L"Ngày sửa"};
            const SortColumn cols[3] = {SortColumn::Name, SortColumn::Size, SortColumn::Modified};
            for (int c = 0; c < 3; ++c) {
                std::wstring label = names[c];
                if (s.column == cols[c]) label += s.descending ? L"  ▼" : L"  ▲";
                const bool hovered = hover_.pane == side && hover_.kind == HitKind::Header && hover_.index == static_cast<size_t>(c);
                const D2D1_RECT_F cell = D2D1::RectF(L.colLeft[c], L.header.top + 2, L.colRight[c], L.header.bottom - 2);
                if (hovered) renderer_.FillRounded(cell, 4, theme_.hover);
                const D2D1_RECT_F text = c == 0 ? D2D1::RectF(cell.left + 26, cell.top, cell.right - 6, cell.bottom)
                                       : c == 1 ? D2D1::RectF(cell.left + 4, cell.top, cell.right - 10, cell.bottom)
                                                : D2D1::RectF(cell.left + 10, cell.top, cell.right - 6, cell.bottom);
                renderer_.Text(label, text, theme_.textDim, c == 1 ? TextStyle::Right : TextStyle::Small);
                // Vạch chia cột (kéo để đổi độ rộng).
                const bool dividerHot = (hover_.pane == side && hover_.kind == HitKind::HeaderDivider &&
                                         hover_.index == static_cast<size_t>(c)) ||
                                        (columnDrag_ && columnDrag_->column == c);
                renderer_.Line({L.colRight[c] - 0.5f, L.header.top + 6}, {L.colRight[c] - 0.5f, L.header.bottom - 6},
                               dividerHot ? theme_.accent : theme_.border, dividerHot ? 2.0f : 1.0f);
            }
            renderer_.PopClip();
        }
        renderer_.Line({L.header.left, L.header.bottom - 0.5f}, {L.header.right, L.header.bottom - 0.5f}, theme_.border);
    }

    // --- Danh sách ---
    renderer_.Fill(D2D1::RectF(L.bounds.left, L.list.top - (L.mode == ViewMode::Details ? 0 : 4), L.bounds.right, L.list.bottom),
                   theme_.pane);
    if (tab) PaintItems(side, *tab);

    // --- Thanh trạng thái ---
    renderer_.Fill(L.status, theme_.pane);
    if (tab && tab->view.snapshot) {
        const DirectoryView& v = tab->view;
        size_t dirs = 0, files = 0;
        for (uint32_t i : v.order) (v.snapshot->entries[i].IsDirectory() ? dirs : files)++;
        std::wstring s = std::to_wstring(dirs) + L" thư mục, " + std::to_wstring(files) + L" file";
        if (!tab->selection.entries.empty()) {
            uint64_t bytes = 0;
            size_t selectedFiles = 0;
            for (uint32_t e : tab->selection.entries) {
                const FileEntry& fe = v.snapshot->entries[e];
                if (fe.IsDirectory()) continue;
                bytes += fe.size;
                ++selectedFiles;
            }
            s += L"   ·   Đã chọn " + std::to_wstring(tab->selection.entries.size());
            if (selectedFiles > 0) s += L" (" + FormatSize(bytes) + L")";
        }
        if (!typeAhead_.empty() && GetTickCount64() - typeAheadTick_ < 1000) s += L"   ·   Tìm: " + typeAhead_;
        renderer_.Text(s, D2D1::RectF(L.status.left + 12, L.status.top, L.status.right - 10, L.status.bottom),
                       theme_.textDim, TextStyle::Small);
    } else if (tab && tab->loadState == LoadState::Loading) {
        renderer_.Text(L"Đang tải…", D2D1::RectF(L.status.left + 12, L.status.top, L.status.right, L.status.bottom),
                       theme_.textDim, TextStyle::Small);
    }
    renderer_.Line({L.status.left, L.status.top + 0.5f}, {L.status.right, L.status.top + 0.5f}, theme_.border);
}

void MainWindow::PaintItemIcon(const TabState& tab, const FileEntry& e, const D2D1_RECT_F& box, float sizeDip,
                               bool thumbnail) {
    const Path path = tab.currentPath.Join(tab.view.snapshot->Name(e));
    const uint32_t px = Px(sizeDip);
    bool drawn = false;
    if (thumbnail && !e.IsDirectory() && HasVisualThumbnail(tab.view.snapshot->Name(e))) {
        if (ID2D1Bitmap* thumb = icons_->Thumbnail(path, px, renderer_)) {
            renderer_.DrawBitmap(thumb, FitRect(thumb, box));
            drawn = true;
        }
    }
    if (!drawn) {
        if (ID2D1Bitmap* icon = icons_->Icon(e.iconClass, path, px, renderer_)) {
            renderer_.DrawBitmap(icon, box);
        } else {
            const D2D1_COLOR_F placeholder = e.IsDirectory() ? Rgb(0xE8B94A, 0.9f) : Rgb(0x9A9A9A, 0.35f);
            renderer_.FillRounded(Inset(box, sizeDip / 16, sizeDip / 8), 2, placeholder);
        }
    }
    // Overlay của Shell (Dropbox, OneDrive, shortcut...) vẽ đè cùng cỡ.
    if (ID2D1Bitmap* overlay = icons_->Overlay(path, px, renderer_)) renderer_.DrawBitmap(overlay, box);
}

void MainWindow::PaintItems(PaneSide side, const TabState& tab) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const bool paneActive = ActiveSide() == side;
    const DirectoryView& view = tab.view;

    if (!view.snapshot) {
        if (tab.loadState == LoadState::Loading)
            renderer_.Text(L"Đang tải…", D2D1::RectF(L.list.left, L.list.top, L.list.right, L.list.top + 60),
                           theme_.textDim, TextStyle::Center);
        return;
    }
    if (view.RowCount() == 0) {
        renderer_.Text(tab.filter.text.empty() ? L"Thư mục trống" : L"Không có mục nào khớp",
                       D2D1::RectF(L.list.left, L.list.top, L.list.right, L.list.top + 60), theme_.textDim,
                       TextStyle::Center);
        return;
    }

    const D2D1_RECT_F clip = D2D1::RectF(L.list.left, L.list.top, L.itemsRight,
                                         L.rowMajor || !L.hasScroll ? L.list.bottom : L.list.bottom - kScrollW);
    renderer_.PushClip(clip);
    const DirectorySnapshot& snap = *view.snapshot;
    const auto& sel = tab.selection.entries;
    const size_t first = L.topLine * L.perLine;
    const size_t last = std::min(view.RowCount(), (L.topLine + L.visibleLines + 1) * L.perLine);
    for (size_t idx = first; idx < last; ++idx) {
        const uint32_t entryIndex = view.order[idx];
        const FileEntry& e = snap.entries[entryIndex];
        const D2D1_RECT_F r = ItemRect(side, idx);
        const D2D1_RECT_F bg = L.mode == ViewMode::Details ? D2D1::RectF(r.left + 4, r.top + 1, r.right - 4, r.bottom - 1)
                                                           : Inset(r, 2, 2);

        const bool selected = std::binary_search(sel.begin(), sel.end(), entryIndex);
        const bool focused = tab.selection.focus && *tab.selection.focus == entryIndex;
        if (selected) renderer_.FillRounded(bg, 4, paneActive ? theme_.selection : theme_.selectionInactive);
        else if (hover_.kind == HitKind::Item && hover_.pane == side && hover_.index == idx)
            renderer_.FillRounded(bg, 4, theme_.hover);
        if (focused && paneActive && (!selected || sel.size() > 1)) renderer_.Stroke(bg, theme_.accent, 1.0f);

        const std::wstring name = DisplayName(snap.Name(e), e.IsDirectory());
        const D2D1_COLOR_F textColor = e.IsHidden() ? theme_.textDim : theme_.text;
        switch (L.mode) {
        case ViewMode::Details: {
            const float iy = r.top + (L.itemH - kIcon) / 2;
            PaintItemIcon(tab, e, D2D1::RectF(L.colLeft[0] + 4, iy, L.colLeft[0] + 4 + kIcon, iy + kIcon), kIcon, false);
            renderer_.Text(name, D2D1::RectF(L.colLeft[0] + 26, r.top, L.colRight[0] - 6, r.bottom), textColor);
            if (!e.IsDirectory())
                renderer_.Text(FormatSize(e.size), D2D1::RectF(L.colLeft[1] + 4, r.top, L.colRight[1] - 10, r.bottom),
                               theme_.textDim, TextStyle::Right);
            renderer_.Text(FormatTime(e.modifiedTime), D2D1::RectF(L.colLeft[2] + 10, r.top, L.colRight[2] - 6, r.bottom),
                           theme_.textDim, TextStyle::Small);
            break;
        }
        case ViewMode::List:
        case ViewMode::SmallIcons: {
            const float iy = r.top + (L.itemH - kIcon) / 2;
            PaintItemIcon(tab, e, D2D1::RectF(r.left + 6, iy, r.left + 6 + kIcon, iy + kIcon), kIcon, false);
            renderer_.Text(name, D2D1::RectF(r.left + 28, r.top, r.right - 6, r.bottom), textColor);
            break;
        }
        case ViewMode::LargeIcons: {
            const float cx = (r.left + r.right) / 2;
            const D2D1_RECT_F box = D2D1::RectF(cx - kLargeIcon / 2, r.top + 6, cx + kLargeIcon / 2, r.top + 6 + kLargeIcon);
            PaintItemIcon(tab, e, box, kLargeIcon, true);
            renderer_.Text(name, D2D1::RectF(r.left + 4, r.top + kLargeIcon + 10, r.right - 4, r.bottom - 4), textColor,
                           TextStyle::CenterWrap);
            break;
        }
        }
    }
    renderer_.PopClip();

    if (L.hasScroll) renderer_.FillRounded(L.scrollThumb, 3, theme_.scrollThumb);
}

void MainWindow::PaintPreview() {
    if (!showPreview_) return;
    renderer_.Fill(previewArea_, theme_.pane);
    renderer_.Line({previewArea_.left - 0.5f, previewArea_.top}, {previewArea_.left - 0.5f, previewArea_.bottom},
                   theme_.border);
    const D2D1_RECT_F inner = Inset(previewArea_, 16, 16);
    const TabState* tab = ActiveTab();
    auto message = [&](const std::wstring& text) {
        renderer_.Text(text, D2D1::RectF(inner.left, inner.top + 40, inner.right, inner.top + 120), theme_.textDim,
                       TextStyle::CenterWrap);
    };
    if (!tab || !tab->view.snapshot) {
        message(L"Chọn một mục để xem trước");
        return;
    }
    const DirectorySnapshot& snap = *tab->view.snapshot;
    const auto& sel = tab->selection.entries;
    if (sel.size() > 1) {
        uint64_t bytes = 0;
        for (uint32_t i : sel) bytes += snap.entries[i].size;
        message(L"Đã chọn " + std::to_wstring(sel.size()) + L" mục\n" + FormatSize(bytes));
        return;
    }
    std::optional<uint32_t> entry;
    if (sel.size() == 1) entry = sel[0];
    else if (tab->selection.focus) entry = tab->selection.focus;
    if (!entry || *entry >= snap.entries.size()) {
        message(L"Chọn một mục để xem trước");
        return;
    }

    const FileEntry& e = snap.entries[*entry];
    const Path path = tab->currentPath.Join(snap.Name(e));
    const float boxW = inner.right - inner.left;
    D2D1_RECT_F imageBox = D2D1::RectF(inner.left, inner.top, inner.right, inner.top + std::min(boxW, 240.0f));
    float metaTop = imageBox.bottom + 16;
    bool drawn = false;

    if (!e.IsDirectory()) {
        const uint32_t px = std::min<uint32_t>(1024, (Px(boxW) + 63) / 64 * 64);   // làm tròn để dùng lại cache
        if (ID2D1Bitmap* thumb = icons_->Thumbnail(path, px, renderer_)) {
            renderer_.DrawBitmap(thumb, FitRect(thumb, imageBox));
            drawn = true;
        } else if (icons_->ThumbnailUnavailable(path, px)) {
            // Không có thumbnail: thử xem nội dung văn bản.
            if (!previewText_ || !(previewText_->path == path)) LoadPreviewText(path);
            if (previewText_ && previewText_->path == path && !previewText_->loading && !previewText_->binary &&
                !previewText_->text.empty()) {
                const D2D1_RECT_F textBox = D2D1::RectF(inner.left, inner.top, inner.right, std::max(inner.top + 120, inner.bottom - 130));
                renderer_.FillRounded(textBox, 6, theme_.chrome);
                renderer_.PushClip(Inset(textBox, 8, 8));
                renderer_.Text(previewText_->text, Inset(textBox, 10, 8), theme_.text, TextStyle::Mono);
                renderer_.PopClip();
                metaTop = textBox.bottom + 14;
                drawn = true;
            }
        }
    }
    if (!drawn) {
        const float s = 96;
        const float cx = (imageBox.left + imageBox.right) / 2, cy = (imageBox.top + imageBox.bottom) / 2;
        const D2D1_RECT_F box = D2D1::RectF(cx - s / 2, cy - s / 2, cx + s / 2, cy + s / 2);
        if (ID2D1Bitmap* icon = icons_->Icon(e.iconClass, path, Px(s), renderer_)) renderer_.DrawBitmap(icon, box);
        if (ID2D1Bitmap* overlay = icons_->Overlay(path, Px(s), renderer_)) renderer_.DrawBitmap(overlay, box);
    }

    // Thông tin.
    renderer_.Text(win32::Widen(snap.Name(e)), D2D1::RectF(inner.left, metaTop, inner.right, metaTop + 40), theme_.text,
                   TextStyle::BoldWrap);
    float y = metaTop + 44;
    auto row = [&](const wchar_t* label, const std::wstring& value) {
        if (value.empty()) return;
        renderer_.Text(label, D2D1::RectF(inner.left, y, inner.left + 84, y + 20), theme_.textDim, TextStyle::Small);
        renderer_.Text(value, D2D1::RectF(inner.left + 84, y, inner.right, y + 20), theme_.text, TextStyle::Small);
        y += 22;
    };
    std::wstring type = L"Thư mục";
    if (!e.IsDirectory()) {
        const std::wstring n = win32::Widen(snap.Name(e));
        const size_t dot = n.rfind(L'.');
        std::wstring ext = dot != std::wstring::npos && dot > 0 ? n.substr(dot + 1) : L"";
        for (auto& c : ext) c = static_cast<wchar_t>(towupper(c));
        type = ext.empty() ? L"Tệp" : L"Tệp " + ext;
    }
    row(L"Loại", type);
    if (!e.IsDirectory()) row(L"Kích thước", FormatSize(e.size) + L" (" + std::to_wstring(e.size) + L" byte)");
    row(L"Ngày sửa", FormatTime(e.modifiedTime));
}

void MainWindow::PaintJobs() {
    if (jobLayout_.empty()) return;
    renderer_.Fill(jobsArea_, theme_.chrome);
    renderer_.Line({jobsArea_.left, jobsArea_.top + 0.5f}, {jobsArea_.right, jobsArea_.top + 0.5f}, theme_.border);
    for (size_t i = 0; i < jobLayout_.size(); ++i) {
        const JobLayout& L = jobLayout_[i];
        const JobProgress& j = jobSnapshot_[i];
        const bool finished = IsFinished(j.state);

        const D2D1_COLOR_F textColor = j.state == JobState::Failed ? theme_.error : theme_.text;
        renderer_.Text(JobSummary(j), L.text, textColor, TextStyle::Small);

        double ratio = 0;
        if (j.bytesTotal > 0) ratio = static_cast<double>(j.bytesDone) / static_cast<double>(j.bytesTotal);
        else if (j.filesTotal > 0) ratio = static_cast<double>(j.filesDone) / static_cast<double>(j.filesTotal);
        if (j.state == JobState::Completed) ratio = 1;
        renderer_.FillRounded(L.bar, 3, theme_.progressTrack);
        if (ratio > 0) {
            D2D1_RECT_F fill = L.bar;
            fill.right = fill.left + (L.bar.right - L.bar.left) * static_cast<float>(std::min(1.0, ratio));
            renderer_.FillRounded(fill, 3, j.state == JobState::Failed ? theme_.error : theme_.accent);
        }

        auto button = [&](const D2D1_RECT_F& r, const wchar_t* label, HitKind kind, TextStyle style) {
            if (hover_.kind == kind && hover_.id == j.id) renderer_.FillRounded(r, 4, theme_.hover);
            renderer_.Text(label, r, theme_.textDim, style);
        };
        if (!finished) button(L.pause, j.state == JobState::Paused ? L"▶" : L"⏸", HitKind::JobPause, TextStyle::Center);
        button(L.cancel, Glyph::Close, HitKind::JobCancel, TextStyle::Icon);
    }
}

void MainWindow::UpdateTimers() {
    bool anyActive = false, anyFailed = false;
    for (const auto& j : jobSnapshot_) {
        if (!IsFinished(j.state)) anyActive = true;
        if (j.state == JobState::Failed) anyFailed = true;
    }
    if (anyActive != jobTimer_) {
        if (anyActive) SetTimer(hwnd_, 1, 150, nullptr);
        else KillTimer(hwnd_, 1);
        jobTimer_ = anyActive;
    }
    // Mọi job đã xong và không có lỗi → tự ẩn sau 4 giây. Job lỗi giữ lại tới khi người dùng đóng.
    const bool wantClear = !jobSnapshot_.empty() && !anyActive && !anyFailed;
    if (wantClear != clearTimer_) {
        if (wantClear) SetTimer(hwnd_, 2, 4000, nullptr);
        else KillTimer(hwnd_, 2);
        clearTimer_ = wantClear;
    }
}

// ---------------------------------------------------------------------------
// Hit-test
// ---------------------------------------------------------------------------

Hit MainWindow::HitTest(float x, float y) const {
    Hit hit;

    // Thanh tiêu đề.
    if (Contains(titleBar_, x, y)) {
        if (Contains(captionClose_, x, y)) hit.kind = HitKind::CaptionClose;
        else if (Contains(captionMax_, x, y)) hit.kind = HitKind::CaptionMax;
        else if (Contains(captionMin_, x, y)) hit.kind = HitKind::CaptionMin;
        else if (Contains(dualToggle_, x, y)) hit.kind = HitKind::DualToggle;
        else hit.kind = HitKind::Caption;
        if (hit.kind != HitKind::Caption) return hit;

        for (int s = 0; s < 2; ++s) {
            const PaneLayout& L = layout_[s];
            if (!L.visible || !Contains(L.tabStrip, x, y)) continue;
            hit.pane = static_cast<PaneSide>(s);
            for (const auto& tr : L.tabRects) {
                if (!Contains(tr.rect, x, y)) continue;
                hit.id = tr.id;
                hit.kind = Contains(tr.close, x, y) ? HitKind::TabClose : HitKind::Tab;
                return hit;
            }
            if (Contains(L.newTab, x, y)) hit.kind = HitKind::NewTab;
        }
        return hit;
    }

    if (Contains(commandBar_, x, y)) {
        for (const ToolButton& b : tools_) {
            if (!Contains(b.rect, x, y)) continue;
            hit.kind = HitKind::Toolbar;
            hit.index = static_cast<size_t>(b.command);
            return hit;
        }
        return hit;
    }

    for (const auto& j : jobLayout_) {
        if (!Contains(j.row, x, y)) continue;
        hit.id = j.id;
        if (Contains(j.cancel, x, y)) hit.kind = HitKind::JobCancel;
        else if (Contains(j.pause, x, y)) hit.kind = HitKind::JobPause;
        return hit;
    }

    if (showSidebar_ && Contains(sidebarArea_, x, y)) {
        for (const auto& row : sidebarRows_) {
            if (!Contains(row.rect, x, y)) continue;
            if (sidebarItems_[row.item].kind == SidebarItem::Kind::Header) break;
            hit.kind = HitKind::Sidebar;
            hit.index = row.item;
            return hit;
        }
        return hit;
    }

    if (showPreview_ && Contains(previewArea_, x, y)) {
        hit.kind = HitKind::Preview;
        return hit;
    }

    for (int s = 0; s < 2; ++s) {
        const PaneLayout& L = layout_[s];
        if (!L.visible || !Contains(L.bounds, x, y)) continue;
        hit.pane = static_cast<PaneSide>(s);
        hit.kind = HitKind::Pane;

        if (Contains(L.pathRow, x, y)) {
            if (Contains(L.navBack, x, y)) hit.kind = HitKind::NavBack;
            else if (Contains(L.navForward, x, y)) hit.kind = HitKind::NavForward;
            else if (Contains(L.navUp, x, y)) hit.kind = HitKind::NavUp;
            else if (Contains(L.navRefresh, x, y)) hit.kind = HitKind::NavRefresh;
            else if (Contains(L.pathBox, x, y)) hit.kind = HitKind::PathBar;
            return hit;
        }
        if (L.hasBanner && Contains(L.banner, x, y)) {
            if (Contains(L.bannerParent, x, y)) hit.kind = HitKind::BannerParent;
            else if (Contains(L.bannerClose, x, y)) hit.kind = HitKind::BannerClose;
            return hit;
        }
        if (L.mode == ViewMode::Details && Contains(L.header, x, y)) {
            for (int c = 0; c < 3; ++c) {
                if (std::fabs(x - L.colRight[c]) <= 4 && L.colRight[c] <= L.itemsRight + 4) {
                    hit.kind = HitKind::HeaderDivider;
                    hit.index = static_cast<size_t>(c);
                    return hit;
                }
            }
            for (int c = 0; c < 3; ++c) {
                if (x >= L.colLeft[c] && x < L.colRight[c]) {
                    hit.kind = HitKind::Header;
                    hit.index = static_cast<size_t>(c);
                    return hit;
                }
            }
            return hit;
        }
        if (L.hasScroll && Contains(L.scrollTrack, x, y)) {
            hit.kind = HitKind::ScrollBar;
            return hit;
        }
        if (Contains(L.list, x, y)) {
            if (auto index = IndexAt(hit.pane, x, y)) {
                hit.kind = HitKind::Item;
                hit.index = *index;
            } else {
                hit.kind = HitKind::ListEmpty;
            }
            return hit;
        }
        return hit;
    }
    return hit;
}

// Dùng ở MainWindow.cpp (kéo đổi độ rộng cột).
float MinColumnWidth(int column) {
    return kMinColumn[std::clamp(column, 0, 2)];
}
