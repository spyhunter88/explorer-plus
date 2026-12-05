// Bố cục, vẽ và hit-test của MainWindow. Toạ độ tính bằng DIP.

#include "MainWindow.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>

#include <shellapi.h>

#include "Format.h"
#include "MainWindowInternal.h"   // chỉ dùng hằng số có tiền tố mainwindow::
#include "win32/Win32Util.h"

namespace {

constexpr float kTitleH = 40;        // thanh tiêu đề chứa tab
constexpr float kTabMinW = 112;      // tab hẹp nhất (còn đọc được vài chữ); hết chỗ thì dồn vào nút "▾ N"
constexpr float kTabMaxW = 220;
constexpr float kNewTabW = 36;
constexpr float kTabListW = 52;     // nút danh sách tab
constexpr float kTabScrollW = 28;   // nút ‹ / › ở hai đầu thanh tab khi thiếu chỗ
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
constexpr float kSideDriveH = 36;   // ổ đĩa trong cây This PC: tên + thanh dung lượng mảnh
constexpr float kPreviewMinW = 200;
constexpr float kSplitterHalf = 4;   // vùng bắt chuột ±4 DIP quanh vạch chia panel xem trước
constexpr float kCrumbPad = 16;      // lề trái + phải của nhãn một đoạn địa chỉ
constexpr float kCrumbChevronW = 18;
constexpr float kCrumbOverflowW = 26;
constexpr float kMinColumn[kColumnCount] = {80, 60, 50, 70};
constexpr float kDriveTileW = 290;   // ô ổ đĩa trong This PC
constexpr float kDriveTileH = 64;
constexpr float kDriveIcon = 40;
constexpr size_t kMaxJobRows = 4;
constexpr float kCutOpacity = 0.45f;   // mục đang bị cắt (Ctrl+X) vẽ mờ, như File Explorer

bool Contains(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

D2D1_RECT_F Inset(const D2D1_RECT_F& r, float dx, float dy) {
    return D2D1::RectF(r.left + dx, r.top + dy, r.right - dx, r.bottom - dy);
}

const D2D1_RECT_F kEmpty = D2D1::RectF(0, 0, 0, 0);

// Đang tải đủ lâu để hiện chỉ báo. Dưới ngưỡng (SSD: vài mili giây) giữ nguyên view cũ, không nháy "Loading…".
bool ShowLoading(const TabState& t) {
    return t.loadState == LoadState::Loading &&
           std::chrono::steady_clock::now() - t.loadStartedAt >= std::chrono::milliseconds(mainwindow::kLoadingShowMs);
}

const wchar_t* ViewModeName(ViewMode m) {
    switch (m) {
    case ViewMode::Details: return L"Details";
    case ViewMode::List: return L"List";
    case ViewMode::SmallIcons: return L"Small icons";
    case ViewMode::LargeIcons: return L"Large icons";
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

// Thời gian video: "1:05", "1:02:03".
std::wstring Clock(double seconds) {
    const long long t = seconds > 0 ? static_cast<long long>(seconds) : 0;
    wchar_t buf[32];
    if (t >= 3600) swprintf_s(buf, L"%lld:%02lld:%02lld", t / 3600, t / 60 % 60, t % 60);
    else swprintf_s(buf, L"%lld:%02lld", t / 60, t % 60);
    return buf;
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

// Mọi mục, kể cả mục thuộc phần đang thu gọn (ComputeLayout bỏ qua chúng khi xếp dòng).
std::vector<MainWindow::SidebarItem> MainWindow::BuildSidebar() const {
    using Kind = SidebarItem::Kind;
    std::vector<SidebarItem> items;
    auto add = [&](Kind kind, int section, std::wstring label, Path path = {}, bool directory = true) {
        items.push_back(SidebarItem{kind, section, std::move(label), std::move(path), {}, {}, directory});
    };

    add(Kind::Header, kSectionQuick, L"Quick access");
    for (const auto& p : places_) add(Kind::Place, kSectionQuick, win32::Widen(p.name), p.path);

    add(Kind::Header, kSectionPinned, L"Pinned");
    for (const auto& p : pinned_) add(Kind::Pinned, kSectionPinned, FolderLabel(p), p);
    if (pinned_.empty()) add(Kind::Hint, kSectionPinned, L"Right-click empty space → Pin");

    if (workspacesEnabled_) {
        add(Kind::Header, kSectionWorkspaces, L"Workspaces");
        size_t shown = 0;
        for (const Workspace& w : workspaces_.items) {
            if (!w.enabled) continue;
            add(Kind::Workspace, kSectionWorkspaces, win32::Widen(w.name));
            items.back().workspaceId = w.id;
            ++shown;
        }
        if (shown == 0) add(Kind::Hint, kSectionWorkspaces, L"Save tabs with the button on the tab bar");
    }

    add(Kind::Header, kSectionRecent, L"Recent");
    for (const auto& r : recent_) add(Kind::Recent, kSectionRecent, win32::Widen(r.name), r.path, r.directory);
    if (recent_.empty()) add(Kind::Hint, kSectionRecent, L"Nothing yet");

    // Cây giống khung điều hướng của Explorer: [điện thoại, OneDrive... cấp cao nhất] → This PC → ổ đĩa → thư mục.
    const bool pcOpen = !(sidebarCollapsed_ & (1u << kSectionComputer));
    // Thêm thư mục con của `dir` (đã nạp) ở độ sâu `depth`, đệ quy vào nút đang mở.
    std::function<void(const Path&, int)> addChildren = [&](const Path& dir, int depth) {
        const auto it = treeChildren_.find(TreeKey(dir));
        if (it == treeChildren_.end()) {
            add(Kind::Hint, kSectionComputer, L"Loading…");
            items.back().depth = depth;
            return;
        }
        for (const Path& child : it->second) {
            add(Kind::TreeFolder, kSectionComputer, win32::Widen(child.FileName()), child);
            SidebarItem& node = items.back();
            node.depth = depth;
            const Utf8 key = TreeKey(child);
            const auto loaded = treeChildren_.find(key);
            node.expandable = loaded == treeChildren_.end() || !loaded->second.empty();   // chưa nạp: giả định có
            node.expanded = treeExpanded_.count(key) > 0;
            if (node.expanded && depth < 40) addChildren(child, depth + 1);
        }
    };
    auto addLocation = [&](const LocationInfo& l, int depth) {
        add(Kind::Location, kSectionComputer, win32::Widen(l.displayName), l.path);
        SidebarItem& node = items.back();
        node.location = l;
        node.depth = depth;
        const Utf8 key = TreeKey(l.path);
        const auto loaded = treeChildren_.find(key);
        node.expandable = l.connected && (loaded == treeChildren_.end() || !loaded->second.empty());
        node.expanded = node.expandable && treeExpanded_.count(key) > 0;
        if (node.expanded) addChildren(l.path, depth + 1);
    };
    // Mục cấp cao nhất của Explorer (Cloud) xếp theo SortOrderIndex quanh This PC: điện thoại đứng trên, ...
    for (const auto& l : locations_)
        if (l.kind == LocationKind::Cloud && l.sortOrder < LocationInfo::kThisPcSortOrder) addLocation(l, 0);
    add(Kind::ThisPc, kSectionComputer, L"This PC", win32::ThisPcPath());
    items.back().expandable = true;
    items.back().expanded = pcOpen;
    // Con của This PC (khi mở): ổ đĩa, rồi ổ mạng chưa nối lại / network location.
    for (const auto& d : pcOpen ? drives_ : std::vector<DriveInfo>{}) {
        add(Kind::Drive, kSectionComputer, win32::Widen(d.displayName), d.root);
        SidebarItem& node = items.back();
        node.drive = d;
        node.depth = 1;
        const Utf8 key = TreeKey(d.root);
        const auto loaded = treeChildren_.find(key);
        node.expandable = d.ready && (loaded == treeChildren_.end() || !loaded->second.empty());
        node.expanded = node.expandable && treeExpanded_.count(key) > 0;
        if (node.expanded) addChildren(d.root, 2);
    }
    if (pcOpen)
        for (const auto& l : locations_)
            if (l.kind != LocationKind::Cloud) addLocation(l, 1);
    // ... OneDrive và các mục khác có SortOrderIndex lớn hơn đứng dưới This PC.
    for (const auto& l : locations_)
        if (l.kind == LocationKind::Cloud && l.sortOrder >= LocationInfo::kThisPcSortOrder) addLocation(l, 0);
    return items;
}

// Cây This PC: nút ›/⌄ trước icon, lùi vào theo độ sâu.
D2D1_RECT_F MainWindow::SidebarChevronRect(const SidebarItem& item, const D2D1_RECT_F& row) const {
    const float x = row.left + 2 + static_cast<float>(item.depth) * 14;
    const float cy = item.kind == SidebarItem::Kind::Drive ? row.top + 14 : (row.top + row.bottom) / 2;
    return D2D1::RectF(x, cy - 10, x + 18, cy + 10);
}

float MainWindow::SidebarTextLeft(const SidebarItem& item, const D2D1_RECT_F& row) const {
    if (item.section != kSectionComputer) return row.left + 36;
    return SidebarChevronRect(item, row).right + 4 + kIcon + 8;
}

// Nút × ở mép phải một dòng "Gần đây".
D2D1_RECT_F MainWindow::SidebarRemoveRect(const D2D1_RECT_F& row) const {
    const float cy = (row.top + row.bottom) / 2;
    return D2D1::RectF(row.right - 28, cy - 11, row.right - 6, cy + 11);
}

const DriveInfo* MainWindow::DriveFor(const Path& root) const {
    for (const DriveInfo& d : drives_)
        if (d.root.Str().size() >= 2 && root.Str().size() >= 2 &&
            towupper(static_cast<wchar_t>(d.root.Str()[0])) == towupper(static_cast<wchar_t>(root.Str()[0])) &&
            root.Str()[1] == ':')
            return &d;
    return nullptr;
}

std::wstring MainWindow::ItemLabel(const TabState& tab, const FileEntry& e) const {
    const std::string_view name = tab.view.snapshot->Name(e);
    if (IsThisPcTab(tab)) return FolderLabel(win32::ChildPath(tab.currentPath, name));
    return DisplayName(name, e.IsDirectory());
}

// Tên loại giống cột "Type" của Explorer. Tra Shell theo đuôi (không đụng tới file), nhớ lại kết quả.
std::wstring MainWindow::TypeName(const TabState& tab, const FileEntry& e) const {
    const std::string_view name = tab.view.snapshot->Name(e);
    if (IsThisPcTab(tab)) {
        const DriveInfo* d = DriveFor(Path(Utf8(name) + "/"));
        switch (d ? d->kind : VolumeKind::Unknown) {
        case VolumeKind::Network: return L"Network Drive";
        case VolumeKind::Removable: return L"Removable Disk";
        case VolumeKind::Virtual: return L"RAM Disk";
        default: return L"Local Disk";
        }
    }
    if (e.IsDirectory()) return L"File folder";
    const std::wstring w = win32::Widen(name);
    const size_t dot = w.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 == w.size()) return L"File";
    std::wstring ext = w.substr(dot);
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    if (auto it = typeNames_.find(ext); it != typeNames_.end()) return it->second;
    // Gọi trong lúc vẽ nhưng không chạm đĩa: SHGFI_USEFILEATTRIBUTES chỉ tra registry theo đuôi file, có cache.
    SHFILEINFOW info{};
    std::wstring type;
    if (SHGetFileInfoW(ext.c_str(), FILE_ATTRIBUTE_NORMAL, &info, sizeof(info), SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES))
        type = info.szTypeName;
    if (type.empty()) {
        type = ext.substr(1);
        for (auto& c : type) c = static_cast<wchar_t>(towupper(c));
        type += L" File";
    }
    typeNames_[ext] = type;
    return type;
}

// ---------------------------------------------------------------------------
// Bố cục
// ---------------------------------------------------------------------------

void MainWindow::LayoutToolbar() {
    tools_.clear();
    const TabState* tab = tabs_ ? ActiveTab() : nullptr;
    const bool searching = tab && ActivePaneSearch(*tab);   // ô tìm kiếm: lệnh áp dụng cho kết quả đang chọn
    const bool hasSelection = searching ? SearchSelectedPath(*tab).has_value()
                                        : tab && tab->view.snapshot && (!tab->selection.entries.empty() || tab->selection.focus);
    const bool canPaste = tab && !tab->currentPath.Empty() && IsClipboardFormatAvailable(CF_HDROP);
    const float top = commandBar_.top + 5, bottom = commandBar_.bottom - 5;
    toolSeparators_.clear();

    // Chỉ icon; tên, phím tắt và trạng thái nằm trong tooltip.
    struct Spec {
        ToolCommand    cmd;
        const wchar_t* glyph;
        std::wstring   tooltip;
        bool           enabled;
        bool           toggled;
        bool           separatorBefore;
    };
    auto onOff = [](bool on) { return on ? L": on" : L": off"; };
    const wchar_t* viewGlyph = viewMode_ == ViewMode::List         ? Glyph::ViewList
                             : viewMode_ == ViewMode::SmallIcons   ? Glyph::ViewSmallIcons
                             : viewMode_ == ViewMode::LargeIcons   ? Glyph::ViewLargeIcons
                                                                   : Glyph::ViewDetails;
    const Spec specs[] = {
        // Thao tác với file.
        {ToolCommand::NewFolder, Glyph::NewFolder, L"New folder (F7)", tab && !tab->currentPath.Empty(), false, false},
        {ToolCommand::Cut, Glyph::Cut, L"Cut (Ctrl+X)", hasSelection, false, true},
        {ToolCommand::Copy, Glyph::Copy, L"Copy (Ctrl+C)", hasSelection, false, false},
        {ToolCommand::Paste, Glyph::Paste, L"Paste (Ctrl+V)", canPaste, false, false},
        {ToolCommand::Rename, Glyph::Rename, L"Rename (F2)", hasSelection && !searching, false, false},
        {ToolCommand::Delete, Glyph::Delete, L"Delete to Recycle Bin (Del)", hasSelection, false, false},
        // Cách xem.
        {ToolCommand::View, viewGlyph, std::wstring(L"View: ") + ViewModeName(viewMode_), true, false, true},
        {ToolCommand::Extensions, Glyph::Extension, std::wstring(L"File name extensions") + onOff(showExtensions_), true,
         showExtensions_, false},
        {ToolCommand::Hidden, Glyph::Hidden, std::wstring(L"Hidden files (Ctrl+H)") + onOff(showHidden_), true,
         showHidden_, false},
        {ToolCommand::Preview, Glyph::Preview, std::wstring(L"Preview pane (Alt+P)") + onOff(showPreview_), true,
         showPreview_, false},
    };
    float x = 8;
    for (const Spec& s : specs) {
        if (s.separatorBefore) {
            toolSeparators_.push_back(x + 5);
            x += 12;
        }
        const float w = s.cmd == ToolCommand::View ? 52.0f : 36.0f;
        tools_.push_back({s.cmd, D2D1::RectF(x, top, x + w, bottom), s.glyph, L"", s.tooltip, s.toggled, s.enabled});
        x += w + 2;
    }
    // Tìm kiếm, Cài đặt: góc phải toolbar.
    const float right = commandBar_.right - 8;
    if (right - 36 > x + 8)
        tools_.push_back({ToolCommand::Settings, D2D1::RectF(right - 36, top, right, bottom), Glyph::Settings, L"",
                          L"Settings (Ctrl+,)", false, true});
    if (right - 74 > x + 8)
        tools_.push_back({ToolCommand::Search, D2D1::RectF(right - 74, top, right - 38, bottom), Glyph::Search, L"",
                          L"Search files and contents (F3)", false, true});
}

void MainWindow::LayoutItems(PaneLayout& L, const TabState* tab) {
    // This PC: lưới ô ổ đĩa, bất kể kiểu xem đang chọn.
    L.drives = tab && IsThisPcTab(*tab);
    const ViewMode mode = L.drives ? ViewMode::SmallIcons : viewMode_;
    L.mode = mode;
    L.rowMajor = mode != ViewMode::List;
    const size_t n = tab ? tab->view.RowCount() : 0;
    const float left = L.list.left, right = L.list.right, top = L.list.top, bottom = L.list.bottom;
    const bool details = mode == ViewMode::Details;
    const float pad = details ? 0.0f : 6.0f;

    switch (mode) {
    case ViewMode::Details: L.itemH = 24; break;
    case ViewMode::List: L.itemW = 240; L.itemH = 24; break;
    case ViewMode::SmallIcons: L.itemW = 200; L.itemH = 26; break;
    case ViewMode::LargeIcons: L.itemW = 112; L.itemH = 124; break;
    }
    if (L.drives) {   // ô co lại theo panel hẹp (vẫn đủ chỗ cho tên và "x free of y")
        L.itemW = std::max(180.0f, std::min(kDriveTileW, right - left - 2 * pad - kScrollW));
        L.itemH = kDriveTileH + 8;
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

    // Cột (Chi tiết). Cột ẩn: trái = phải = 0.
    L.cols = columns_;
    for (int c = 0; c < kColumnCount; ++c) L.colLeft[c] = L.colRight[c] = 0;
    float x = left + 8;
    for (int c : L.cols) {
        L.colLeft[c] = x;
        x += colWidth_[c];
        L.colRight[c] = x;
    }
}

// Ô địa chỉ kiểu Explorer: [icon] [«] [gốc ›] [a ›] [b ›] (vùng trống: bấm để sửa).
// Thiếu chỗ thì ẩn dần các đoạn đầu (luôn giữ đoạn cuối) và hiện nút «.
void MainWindow::LayoutCrumbs(PaneLayout& L, const TabState* tab) {
    L.crumbs.clear();
    L.hiddenCrumbs.clear();
    L.crumbOverflow = L.pathIcon = kEmpty;
    if (!tab) return;
    const Path& path = tab->currentPath.Empty() && tab->pendingNav ? tab->pendingNav->path : tab->currentPath;
    if (path.Empty()) return;

    const float cy = (L.pathBox.top + L.pathBox.bottom) / 2;
    L.pathIcon = D2D1::RectF(L.pathBox.left + 8, cy - kIcon / 2, L.pathBox.left + 8 + kIcon, cy + kIcon / 2);

    // Các đoạn: [This PC], gốc, rồi từng thư mục. Ổ có ký tự nằm dưới This PC (giống Explorer).
    std::vector<PaneLayout::Crumb> all;
    const bool thisPc = win32::IsThisPc(path);
    const Utf8& s = path.Str();
    const size_t rootLen = thisPc ? s.size() : PathRootLength(s);
    if (thisPc || (rootLen >= 2 && s[1] == ':')) all.push_back({win32::ThisPcPath(), L"This PC"});
    Path current = !thisPc && rootLen > 0 ? Path(s.substr(0, rootLen)) : Path();
    if (!current.Empty()) all.push_back({current, FolderLabel(current)});
    size_t pos = rootLen;
    while (pos < s.size()) {
        size_t end = s.find('/', pos);
        if (end == Utf8::npos) end = s.size();
        if (end > pos) {
            const std::string_view name(s.data() + pos, end - pos);
            current = current.Empty() ? Path(Utf8(name)) : current.Join(name);
            all.push_back({current, win32::Widen(name)});
        }
        pos = end + 1;
    }
    if (all.empty()) return;

    const float top = L.pathBox.top + 3, bottom = L.pathBox.bottom - 3;
    const float x0 = L.pathIcon.right + 4;
    // Chừa chỗ cho nút Làm mới trong ô, cộng vùng trống để bấm vào sửa.
    const float boxRight = L.navRefresh.right > L.navRefresh.left ? L.navRefresh.left : L.pathBox.right;
    const float limit = boxRight - 20;
    std::vector<float> widths;
    float total = 0;
    for (const auto& c : all) {
        widths.push_back(renderer_.MeasureText(c.label, TextStyle::Normal) + kCrumbPad);
        total += widths.back() + kCrumbChevronW;
    }
    size_t first = 0;
    if (x0 + total > limit) {
        const float avail = limit - x0 - kCrumbOverflowW;
        first = all.size() - 1;
        float used = widths[first] + kCrumbChevronW;
        while (first > 0 && used + widths[first - 1] + kCrumbChevronW <= avail) {
            --first;
            used += widths[first] + kCrumbChevronW;
        }
    }

    float x = x0;
    if (first > 0) {
        L.crumbOverflow = D2D1::RectF(x, top, x + kCrumbOverflowW, bottom);
        x += kCrumbOverflowW;
        L.hiddenCrumbs.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(first));
    }
    for (size_t i = first; i < all.size(); ++i) {
        PaneLayout::Crumb c = std::move(all[i]);
        float right = x + widths[i];
        if (right + kCrumbChevronW > limit) right = std::max(x + 24, limit - kCrumbChevronW);   // đoạn cuối quá dài
        c.rect = D2D1::RectF(x, top, right, bottom);
        c.chevron = D2D1::RectF(right, top, right + kCrumbChevronW, bottom);
        x = c.chevron.right;
        L.crumbs.push_back(std::move(c));
    }
}

float MainWindow::PreviewWidthFor(float windowWidth) const {
    // Tối đa 60% cửa sổ, và chừa cho panel ít nhất 200 DIP.
    const float sidebar = showSidebar_ ? std::min(kSidebarW, windowWidth * 0.4f) : 0.0f;
    const float maxW = std::max(kPreviewMinW, std::min(windowWidth * 0.6f, windowWidth - sidebar - 200));
    return std::clamp(previewWidth_, kPreviewMinW, maxW);
}

void MainWindow::ComputeLayout() {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float w = static_cast<float>(rc.right) / Scale();
    const float h = static_cast<float>(rc.bottom) / Scale();
    SyncPaneSearches();   // tab đã đóng / đã đi nơi khác: bỏ truy vấn trước khi tính bố cục

    // --- Thanh tiêu đề ---
    titleBar_ = D2D1::RectF(0, 0, w, kTitleH);
    captionClose_ = D2D1::RectF(w - kCaptionW, 0, w, kTitleH);
    captionMax_ = D2D1::RectF(w - 2 * kCaptionW, 0, w - kCaptionW, kTitleH);
    captionMin_ = D2D1::RectF(w - 3 * kCaptionW, 0, w - 2 * kCaptionW, kTitleH);
    dualToggle_ = D2D1::RectF(captionMin_.left - 44, 6, captionMin_.left - 8, kTitleH - 6);
    appIcon_ = D2D1::RectF(12, 10, 32, 30);
    workspaceButton_ = workspacesEnabled_ ? D2D1::RectF(dualToggle_.left - 40, 6, dualToggle_.left - 4, kTitleH - 6) : kEmpty;
    // Nút "N ⌄" (danh sách tab của panel chạm cụm nút bên phải) nằm sát cụm nút 💾 / ◫; chừa 40 DIP trước nó
    // làm chỗ kéo cửa sổ.
    const float buttonsLeft = workspacesEnabled_ ? workspaceButton_.left : dualToggle_.left;
    const float tabListLeft = buttonsLeft - kTabListW;
    const float tabsRightLimit = tabListLeft - 40;

    // --- Toolbar ---
    commandBar_ = D2D1::RectF(0, kTitleH, w, kTitleH + kToolbarH);
    LayoutToolbar();

    // --- Thanh job ở đáy: chỉ kết quả (xong / lỗi / đã huỷ). Job đang chạy nằm trong ProgressDialog. ---
    jobSnapshot_ = jobs_ ? jobs_->Snapshot() : std::vector<JobProgress>{};
    std::vector<size_t> finishedJobs;
    for (size_t i = 0; i < jobSnapshot_.size(); ++i)
        if (IsFinished(jobSnapshot_[i].state)) finishedJobs.push_back(i);
    const size_t jobRows = std::min(finishedJobs.size(), kMaxJobRows);
    const float jobsTop = h - kJobH * static_cast<float>(jobRows);
    jobsArea_ = D2D1::RectF(0, jobsTop, w, h);
    jobLayout_.clear();
    for (size_t i = 0; i < jobRows; ++i) {
        JobLayout j;
        j.snap = finishedJobs[i];
        j.id = jobSnapshot_[j.snap].id;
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
        // Cây This PC tự ẩn nút con khi đóng (BuildSidebar), nên luôn hiện mọi mục của nó.
        auto shown = [&](const SidebarItem& it) {
            return it.kind == SidebarItem::Kind::Header || it.section == kSectionComputer ||
                   !(sidebarCollapsed_ & (1u << it.section));
        };
        constexpr float kTreeGap = 10;   // khoảng cách phía trên gốc cây This PC (thay cho tiêu đề mục)
        float contentH = 8;
        // Khoảng cách trước mục đầu tiên của cây (điện thoại / OneDrive ở cấp cao nhất có thể đứng trên This PC).
        auto treeStart = [&](size_t i) {
            return sidebarItems_[i].section == kSectionComputer && (i == 0 || sidebarItems_[i - 1].section != kSectionComputer);
        };
        for (size_t i = 0; i < sidebarItems_.size(); ++i)
            if (shown(sidebarItems_[i])) contentH += rowHeight(sidebarItems_[i].kind) + (treeStart(i) ? kTreeGap : 0);
        const float maxScroll = std::max(0.0f, contentH - (sidebarArea_.bottom - sidebarArea_.top));
        sidebarScroll_ = std::clamp(sidebarScroll_, 0.0f, maxScroll);
        float y = sidebarArea_.top + 4 - sidebarScroll_;
        for (size_t i = 0; i < sidebarItems_.size(); ++i) {
            if (!shown(sidebarItems_[i])) continue;
            if (treeStart(i)) y += kTreeGap;
            const float rowH = rowHeight(sidebarItems_[i].kind);
            sidebarRows_.push_back({i, D2D1::RectF(sidebarArea_.left + 6, y, sidebarArea_.right - 6, y + rowH)});
            y += rowH;
        }
    }

    // --- Panel xem trước ---
    // Bắt đầu dưới hàng điều hướng: hàng điều hướng của panel sát bên kéo dài sang tới mép phải cửa sổ, nên ô địa chỉ
    // và ô tìm kiếm không bị panel xem trước đẩy hẹp lại.
    previewArea_ = showPreview_ ? D2D1::RectF(w - PreviewWidthFor(w), bodyTop + kPathH, w, jobsTop) : kEmpty;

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

        // Tab của panel trái bắt đầu ngay sau icon ứng dụng (kể cả khi có sidebar);
        // tab của panel phải nằm ngay trên panel phải.
        const float stripLeft = s == 0 ? appIcon_.right + 8 : split + 4;
        const float stripRight = (s == 0 && dualPane_) ? split - 4 : tabsRightLimit;
        L.tabStrip = D2D1::RectF(stripLeft, 0, std::max(stripLeft, stripRight), kTitleH);

        // Hàng điều hướng: [←][→][↑] [ đường dẫn ⟳ ] [🔍 tìm kiếm]. Panel sát panel xem trước: hàng này phủ cả
        // phía trên panel xem trước.
        float y = bodyTop;
        const bool besidePreview = showPreview_ && (s == 1 || !dualPane_);
        const float pathRight = besidePreview ? w : right;
        L.pathRow = D2D1::RectF(left, y, pathRight, y + kPathH);
        const float by0 = y + 5, by1 = y + kPathH - 5;
        L.navBack = D2D1::RectF(left + 6, by0, left + 38, by1);
        L.navForward = D2D1::RectF(left + 40, by0, left + 72, by1);
        L.navUp = D2D1::RectF(left + 74, by0, left + 106, by1);
        LayoutSearchBox(L, pathRight, by0, by1);   // ô tìm kiếm (MainWindowSearch.cpp)
        // Ô địa chỉ chiếm chỗ còn lại; nút Làm mới nằm trong ô, sát mép phải (như Explorer).
        const float boxLeft = left + 112;
        const bool hasSearchBox = L.searchBox.right > L.searchBox.left;
        const float boxRight = std::max(boxLeft, (hasSearchBox ? L.searchBox.left : pathRight) - 8);
        L.pathBox = D2D1::RectF(boxLeft, by0, boxRight, by1);
        // Panel quá hẹp (ô địa chỉ chỉ còn vài chục DIP): bỏ nút, vẫn còn F5 và menu chuột phải.
        L.navRefresh = boxRight - boxLeft >= 56 ? D2D1::RectF(boxRight - 32, by0 + 2, boxRight - 4, by1 - 2) : kEmpty;
        y += kPathH;

        const TabState* tab = ActiveTab(side);
        LayoutCrumbs(L, tab);
        L.hasBanner = tab && BannerVisible(*tab);
        if (L.hasBanner) {
            L.banner = D2D1::RectF(left, y, right, y + kBannerH);
            y += kBannerH;
            L.bannerClose = D2D1::RectF(right - 104, L.banner.top + 6, right - 10, L.banner.bottom - 6);
            // Nút thứ hai: "Go to parent folder" (thư mục bị mất) hoặc "Try again" (mở thất bại).
            const bool slow = SlowLoading(*tab);
            const bool retry = !slow && !tab->lost && tab->loadState == LoadState::Error && tab->lastError;
            L.bannerParent = !slow && tab->lost ? D2D1::RectF(L.bannerClose.left - 150, L.bannerClose.top,
                                                              L.bannerClose.left - 8, L.bannerClose.bottom)
                           : retry ? D2D1::RectF(L.bannerClose.left - 104, L.bannerClose.top, L.bannerClose.left - 8,
                                                 L.bannerClose.bottom)
                                   : kEmpty;
        } else {
            L.banner = L.bannerClose = L.bannerParent = kEmpty;
        }
        const float contentTop = y;

        if (viewMode_ == ViewMode::Details && !(tab && IsThisPcTab(*tab))) {
            L.header = D2D1::RectF(left, y, right, y + kHeaderH);
            y += kHeaderH;
        } else {
            L.header = kEmpty;
            y += 4;
        }
        L.status = D2D1::RectF(left, jobsTop - kStatusH, right, jobsTop);
        L.list = D2D1::RectF(left, y, right, std::max(y, L.status.top));
        LayoutItems(L, tab);
        // Tab đang có truy vấn: kết quả tìm kiếm thay cho danh sách (đè lên header / list vừa tính).
        L.search = false;
        if (tab) LayoutPaneSearch(L, *tab, contentTop);

        // Tab.
        // Tab: co lại tới kTabMinW; vẫn thiếu chỗ thì chỉ vẽ một đoạn tab liên tiếp chứa tab đang mở, hai đầu có
        // nút ‹ › để dời đoạn đó; phần còn lại cũng mở được từ nút "▾ N" sát mép phải thanh tab.
        L.tabRects.clear();
        L.tabList = L.tabScroll[0] = L.tabScroll[1] = kEmpty;
        L.tabCount = 0;
        if (tabs_) {
            const PaneState& pane = tabs_->State().Pane(side);
            const auto& tabs = pane.tabs;
            const size_t n = tabs.size();
            L.tabCount = n;
            // Panel trái khi có hai panel: nút nằm cuối thanh tab của nó; còn lại: sát cụm nút bên phải.
            const bool listInStrip = s == 0 && dualPane_;
            const float listW = n >= 2 && listInStrip ? kTabListW : 0;
            float avail = std::max(0.0f, L.tabStrip.right - L.tabStrip.left - kNewTabW - listW);
            size_t fit = std::max<size_t>(1, static_cast<size_t>(avail / kTabMinW));
            size_t first = 0, count = n;
            float tabW = n == 0 ? 0 : std::clamp(avail / static_cast<float>(n), kTabMinW, kTabMaxW);
            const bool overflow = n > fit;
            if (overflow) {
                // Thiếu chỗ: thêm nút ‹ ở đầu và › ở cuối đoạn tab.
                avail = std::max(0.0f, avail - 2 * kTabScrollW);
                fit = std::max<size_t>(1, static_cast<size_t>(avail / kTabMinW));
                count = std::min(n, fit);
                tabW = std::min(kTabMaxW, avail / static_cast<float>(count));
                first = std::min(tabFirst_[s], n - count);
                // Giữ vị trí cuộn cũ nếu tab đang mở vẫn nằm trong đoạn đang vẽ. Vừa cuộn bằng ‹ › thì tab đang mở
                // được phép nằm ngoài, tới khi chuyển sang tab khác.
                const TabId activeId = tabs[std::min(pane.activeTab, n - 1)].id;
                if (tabScrollPin_[s] != activeId) {
                    tabScrollPin_[s].reset();
                    if (pane.activeTab < first) first = pane.activeTab;
                    else if (pane.activeTab >= first + count) first = pane.activeTab + 1 - count;
                }
            } else {
                tabScrollPin_[s].reset();
            }
            tabFirst_[s] = first;
            float x = L.tabStrip.left;
            if (overflow) {
                L.tabScroll[0] = D2D1::RectF(x + 1, 8, x + kTabScrollW - 3, kTitleH - 4);
                x += kTabScrollW;
            }
            for (size_t i = first; i < first + count && i < n; ++i) {
                PaneLayout::TabRect tr;
                tr.id = tabs[i].id;
                tr.index = i;
                tr.rect = D2D1::RectF(x, 6, x + tabW - 2, kTitleH);
                const float mid = (tr.rect.top + tr.rect.bottom) / 2;
                tr.close = D2D1::RectF(tr.rect.right - 26, mid - 10, tr.rect.right - 6, mid + 10);
                L.tabRects.push_back(tr);
                x += tabW;
            }
            if (overflow) {
                L.tabScroll[1] = D2D1::RectF(x + 1, 8, x + kTabScrollW - 3, kTitleH - 4);
                x += kTabScrollW;
            }
            L.newTab = D2D1::RectF(x + 2, 8, x + 32, kTitleH - 4);
            if (n >= 2) {
                const float lx = listInStrip ? std::max(L.newTab.right + 4, L.tabStrip.right - kTabListW + 4)
                                             : std::max(L.newTab.right + 4, tabListLeft + 2);
                L.tabList = D2D1::RectF(lx, 8, lx + kTabListW - 6, kTitleH - 4);
            }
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

// Chế độ Chi tiết: nền chọn / hover của một hàng trùng đúng cụm cột đang hiện — mép trái cột đầu trừ lề,
// mép phải cột cuối (không quá vùng danh sách). Chữ của cột cuối vì thế luôn nằm trong khung, và khung phủ
// đúng phần bấm được của hàng (HitTest: bên phải cột cuối là chỗ trống).
D2D1_RECT_F MainWindow::RowFillRect(const PaneLayout& L, const D2D1_RECT_F& row) const {
    if (L.cols.empty()) return D2D1::RectF(row.left + 4, row.top + 1, row.right - 4, row.bottom - 1);
    const float left = L.colLeft[L.cols.front()] - 4;
    const float right = std::min(L.colRight[L.cols.back()], L.itemsRight);
    return D2D1::RectF(left, row.top + 1, std::max(left, right), row.bottom - 1);
}

D2D1_RECT_F MainWindow::NameRect(PaneSide side, size_t index) const {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const D2D1_RECT_F r = ItemRect(side, index);
    if (L.drives) return D2D1::RectF(r.left + 60, r.top + 6, r.right - 8, r.top + 30);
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
    if (SlowLoading(tab)) return true;   // "Đang chờ …" + Cancel (tab và panel khác vẫn dùng bình thường)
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
    if (SlowLoading(tab) && tab.pendingNav) {
        const auto waited = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() -
                                                                             tab.loadStartedAt);
        const std::wstring name = TabTitle(tab.pendingNav->path);
        const bool stuck = app_ && app_->Vfs().DomainStatus(tab.pendingNav->path).health == IoDomainHealth::Unresponsive;
        return (stuck ? L"⚠  \"" + name + L"\" isn't responding" : L"⏳  Waiting for \"" + name + L"\" to respond") +
               L"… " + std::to_wstring(waited.count()) + L" s. Other tabs keep working.";
    }
    if (tab.lost) {
        std::wstring s = L"⚠  This folder is no longer accessible: " + shortError(tab.lost->error);
        if (tab.lost->parentStatus == ParentStatus::Missing) s += L". Its parent folder is gone too.";
        return s;
    }
    if (tab.lastError) return L"⚠  Couldn't open \"" + TabTitle(tab.lastError->path) + L"\": " + shortError(*tab.lastError);
    return {};
}

// ---------------------------------------------------------------------------
// Vẽ
// ---------------------------------------------------------------------------

void MainWindow::Paint() {
    SyncShellWindow();
    if (!tabs_) return;
    ApplyPendingSelections();
    UpdateLoadingTimer();   // có tab đang tải: vẽ lại theo nhịp tới khi xong
    ComputeLayout();
    if (!renderer_.BeginFrame(theme_.background)) return;

    // Đang kéo-thả: tô sáng nơi sẽ thả bằng đúng kiểu tô của hover.
    const Hit savedHover = hover_;
    if (dropHover_) hover_ = *dropHover_;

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
    if (!dropHover_) PaintTooltip();
    hover_ = savedHover;

    renderer_.EndFrame();
    UpdateTimers();
}

void MainWindow::PaintTitleBar() {
    renderer_.Fill(titleBar_, theme_.chrome);
    // Chỉ icon ứng dụng; tên hiện trong tooltip khi rê chuột.
    PaintAppIcon();

    // Đường kẻ ngăn thanh tab và phần bên dưới, chừa chỗ dưới tab đang mở để tab nối liền toolbar.
    std::vector<std::pair<float, float>> gaps;
    for (int s = 0; s < 2; ++s) {
        const PaneLayout& L = layout_[s];
        if (!L.visible) continue;
        const PaneState& pane = tabs_->State().Pane(static_cast<PaneSide>(s));
        for (const auto& tr : L.tabRects)
            if (tr.index == pane.activeTab) gaps.emplace_back(tr.rect.left, tr.rect.right);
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

    // Nút lưu tab vào workspace.
    if (workspacesEnabled_) {
        if (hover_.kind == HitKind::WorkspaceSave) renderer_.FillRounded(workspaceButton_, 4, theme_.hover);
        renderer_.Text(Glyph::Save, workspaceButton_, glyph, TextStyle::Icon);
    }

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

// Cùng hình với src/ui/win32/app.ico: ô vuông bo góc xanh, khung trắng chia đôi (hai panel).
void MainWindow::PaintAppIcon() {
    const D2D1_RECT_F& r = appIcon_;
    const float s = (r.right - r.left) / 20;   // thiết kế trên lưới 20×20
    const D2D1_COLOR_F blue = windowActive_ ? Rgb(0x1F6FEB) : Rgb(0x1F6FEB, 0.6f);
    const D2D1_COLOR_F white = Rgb(0xFFFFFF);
    renderer_.FillRounded(r, 4 * s, blue);
    const D2D1_RECT_F frame = Inset(r, 4 * s, 5 * s);
    renderer_.FillRounded(frame, 1.5f * s, white);
    renderer_.FillRounded(Inset(frame, 1.5f * s, 1.5f * s), 0.5f * s, blue);
    const float mid = (r.left + r.right) / 2;
    renderer_.Line({mid, frame.top + 1}, {mid, frame.bottom - 1}, white, 1.5f * s);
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
        const bool isActive = tr.index == pane.activeTab;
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
            if (i + 1 < L.tabRects.size() && L.tabRects[i + 1].index != pane.activeTab)
                renderer_.Line({tr.rect.right + 1, tr.rect.top + 9}, {tr.rect.right + 1, tr.rect.bottom - 9},
                               theme_.border);
        }

        if (ID2D1Bitmap* icon = icons_->Icon(win32::kIconClassFolder, Path("Folder"), Px(kIcon), renderer_)) {
            const float iy = (tr.rect.top + tr.rect.bottom - kIcon) / 2;
            renderer_.DrawBitmap(icon, D2D1::RectF(tr.rect.left + 10, iy, tr.rect.left + 10 + kIcon, iy + kIcon));
        }
        std::wstring title = TabLabel(*t);
        if (ShowLoading(*t)) title = L"⋯ " + title;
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
    // Nút ‹ / ›: mờ khi đã tới đầu / cuối; màu nhấn khi tab đang mở bị cuộn khuất về phía đó.
    if (!L.tabRects.empty() && L.tabScroll[0].right > L.tabScroll[0].left) {
        for (int i = 0; i < 2; ++i) {
            const bool enabled = L.CanScrollTabs(i == 1);
            const bool hidesActive = i == 0 ? pane.activeTab < L.tabRects.front().index
                                            : pane.activeTab > L.tabRects.back().index;
            if (enabled && hover_.kind == HitKind::TabScroll && hover_.pane == side && hover_.index == static_cast<size_t>(i))
                renderer_.FillRounded(L.tabScroll[i], 4, theme_.hover);
            const D2D1_COLOR_F color = !enabled ? Rgb(0x9A9A9A, 0.55f) : hidesActive ? theme_.accent : theme_.textDim;
            renderer_.Text(i == 0 ? Glyph::ChevronLeft : Glyph::ChevronRight, L.tabScroll[i], color, TextStyle::Icon);
        }
    }
    // Đang kéo tab: vạch chèn ở khe sẽ thả (khe tính theo PaneState::tabs).
    if (tabDropMark_ && tabDropMark_->pane == side) {
        const size_t slot = tabDropMark_->slot;
        float x = L.tabRects.empty() ? L.tabStrip.left + 2 : L.tabRects.back().rect.right + 1;
        for (const auto& tr : L.tabRects)
            if (tr.index == slot) {
                x = tr.rect.left - 1;
                break;
            }
        renderer_.FillRounded(D2D1::RectF(x - 1.5f, L.tabStrip.top + 8, x + 1.5f, L.tabStrip.bottom - 4), 1.5f,
                              theme_.accent);
    }
    renderer_.PopClip();
    // Nút danh sách tab: "N ⌄" (có thể nằm ngoài thanh tab, sát cụm nút bên phải);
    // có tab không vẽ được (thiếu chỗ) thì số màu nhấn.
    if (L.tabCount >= 2) {
        const bool hot = hover_.kind == HitKind::TabList && hover_.pane == side;
        if (hot) renderer_.FillRounded(L.tabList, 4, theme_.hover);
        const bool hidden = L.tabRects.size() < L.tabCount;
        const D2D1_RECT_F r = L.tabList;
        renderer_.Text(std::to_wstring(L.tabCount), D2D1::RectF(r.left + 4, r.top, r.right - 18, r.bottom),
                       hidden ? theme_.accent : theme_.textDim, TextStyle::Right);
        renderer_.Text(Glyph::ChevronDown, D2D1::RectF(r.right - 20, r.top, r.right - 2, r.bottom), theme_.textDim,
                       TextStyle::Icon);
    }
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
        if (b.command == ToolCommand::View)
            renderer_.Text(Glyph::ChevronDown, D2D1::RectF(b.rect.left + 30, b.rect.top, b.rect.right - 4, b.rect.bottom),
                           theme_.textDim, TextStyle::Icon);
    }
    for (float x : toolSeparators_)
        renderer_.Line({x + 0.5f, commandBar_.top + 12}, {x + 0.5f, commandBar_.bottom - 12}, theme_.border);
    renderer_.Line({commandBar_.left, commandBar_.bottom - 0.5f}, {commandBar_.right, commandBar_.bottom - 0.5f},
                   theme_.border);
}

// Vùng gắn tooltip + nội dung cho phần tử đang rê chuột (nullopt: không có tooltip).
std::optional<std::pair<D2D1_RECT_F, std::wstring>> MainWindow::TooltipFor(const Hit& hit) const {
    const PaneLayout& L = layout_[static_cast<int>(hit.pane)];
    switch (hit.kind) {
    case HitKind::Toolbar:
        for (const ToolButton& b : tools_)
            if (static_cast<size_t>(b.command) == hit.index) return std::pair{b.rect, b.tooltip};
        return std::nullopt;
    case HitKind::AppIcon: return std::pair{appIcon_, std::wstring(L"ExplorerPlus")};
    case HitKind::DualToggle:
        return std::pair{dualToggle_, std::wstring(dualPane_ ? L"Close second pane (Ctrl+\\)" : L"Open second pane (Ctrl+\\)")};
    case HitKind::NewTab: return std::pair{L.newTab, std::wstring(L"New tab (Ctrl+T)")};
    case HitKind::TabScroll: {
        if (hit.index > 1 || L.tabRects.empty()) return std::nullopt;
        const size_t hidden = hit.index == 0 ? L.tabRects.front().index : L.tabCount - 1 - L.tabRects.back().index;
        return std::pair{L.tabScroll[hit.index],
                         std::wstring(hit.index == 0 ? L"Scroll tabs left" : L"Scroll tabs right") +
                             (hidden ? L" (" + std::to_wstring(hidden) + L" hidden)" : std::wstring())};
    }
    case HitKind::TabList:
        return std::pair{L.tabList, L"All tabs (" + std::to_wstring(L.tabCount) + L")" +
                                        (L.tabRects.size() < L.tabCount
                                             ? L" · " + std::to_wstring(L.tabCount - L.tabRects.size()) + L" hidden"
                                             : std::wstring())};
    case HitKind::Tab:
        for (const auto& tr : L.tabRects)
            if (tr.id == hit.id)
                if (const TabState* t = tabs_->FindTab(tr.id)) {
                    const Path& p = t->currentPath.Empty() && t->pendingNav ? t->pendingNav->path : t->currentPath;
                    if (!p.Empty()) return std::pair{tr.rect, DisplayPath(p)};
                }
        return std::nullopt;
    case HitKind::WorkspaceSave: {
        std::wstring text = L"Save tabs to a workspace";
        if (currentWorkspace_)
            if (const Workspace* w = workspaces_.Find(*currentWorkspace_)) text += L" (current: " + win32::Widen(w->name) + L")";
        return std::pair{workspaceButton_, text};
    }
    case HitKind::NavBack: return std::pair{L.navBack, std::wstring(L"Back (Alt+←) · right-click: history")};
    case HitKind::NavForward: return std::pair{L.navForward, std::wstring(L"Forward (Alt+→) · right-click: history")};
    case HitKind::NavUp: return std::pair{L.navUp, std::wstring(L"Up one level (Alt+↑)")};
    case HitKind::NavRefresh: return std::pair{L.navRefresh, std::wstring(L"Refresh (F5)")};
    case HitKind::CrumbOverflow: return std::pair{L.crumbOverflow, std::wstring(L"Hidden parent folders")};
    case HitKind::SidebarRemove:
        for (const SidebarRow& row : sidebarRows_)
            if (row.item == hit.index) return std::pair{SidebarRemoveRect(row.rect), std::wstring(L"Remove from Recent")};
        return std::nullopt;
    case HitKind::Sidebar: {
        if (hit.index >= sidebarItems_.size()) return std::nullopt;
        const SidebarItem& item = sidebarItems_[hit.index];
        std::wstring text;
        switch (item.kind) {
        case SidebarItem::Kind::Drive: {   // ổ đĩa trong cây: dung lượng
            const DriveInfo& d = item.drive;
            text = d.ready && d.totalBytes > 0 ? FormatSize(d.freeBytes) + L" free of " + FormatSize(d.totalBytes)
                   : d.kind == VolumeKind::Network && d.spacePending && d.ready
                       ? std::wstring(L"Network drive · checking…")
                   : d.kind == VolumeKind::Network ? std::wstring(L"Disconnected · click to reconnect")
                                                   : std::wstring(L"Not ready");
            break;
        }
        case SidebarItem::Kind::Location: {
            const LocationInfo& l = item.location;
            if (!l.connected) {
                text = L"Disconnected · click to reconnect (" + win32::Widen(l.remote) + L")";
                break;
            }
            text = DisplayPath(item.path);
            if (app_) {
                const IoDomainStatus st = app_->Vfs().DomainStatus(item.path);
                if (st.health == IoDomainHealth::Unresponsive) text += L"  ·  not responding";
                else if (st.health == IoDomainHealth::Slow) text += L"  ·  responding slowly";
            }
            break;
        }
        // Truy cập nhanh, Đã ghim, Gần đây, thư mục trong cây: đường dẫn đầy đủ.
        case SidebarItem::Kind::Place:
        case SidebarItem::Kind::Pinned:
        case SidebarItem::Kind::Recent:
        case SidebarItem::Kind::TreeFolder:
            if (!item.path.Empty() && !win32::IsThisPc(item.path)) text = DisplayPath(item.path);
            break;
        case SidebarItem::Kind::Workspace:
            if (const Workspace* w = workspaces_.Find(item.workspaceId)) text = WorkspaceSummary(*w);
            break;
        default: break;
        }
        if (text.empty()) return std::nullopt;
        for (const SidebarRow& row : sidebarRows_)
            if (row.item == hit.index) return std::pair{row.rect, text};
        return std::nullopt;
    }
    default: return std::nullopt;
    }
}

void MainWindow::PaintTooltip() {
    const auto tip = TooltipFor(hover_);
    if (!tip) return;
    const auto& [anchor, text] = *tip;
    const float windowRight = titleBar_.right;
    // Đường dẫn dài: không rộng quá cửa sổ (phần thừa bị cắt).
    const float w = std::min(renderer_.MeasureText(text, TextStyle::Small) + 16, std::max(windowRight - 8, 40.0f));
    float left = std::min(anchor.left, windowRight - w - 4);
    left = std::max(left, 4.0f);
    const D2D1_RECT_F r = D2D1::RectF(left, anchor.bottom + 6, left + w, anchor.bottom + 30);
    renderer_.FillRounded(r, 4, theme_.border);
    renderer_.FillRounded(Inset(r, 1, 1), 3, theme_.chrome);
    renderer_.Text(text, Inset(r, 8, 0), theme_.text, TextStyle::Small);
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
            // [⌄] Tiêu đề  — bấm để thu gọn / mở rộng.
            const D2D1_RECT_F band = D2D1::RectF(r.left, r.top + 6, r.right, r.bottom - 2);
            if (hover_.kind == HitKind::SidebarSection && hover_.index == static_cast<size_t>(item.section))
                renderer_.FillRounded(band, 5, theme_.hover);
            const bool collapsed = (sidebarCollapsed_ & (1u << item.section)) != 0;
            renderer_.Text(collapsed ? Glyph::ChevronRight : Glyph::ChevronDown,
                           D2D1::RectF(band.left + 4, band.top, band.left + 22, band.bottom), theme_.textDim,
                           TextStyle::Icon);
            renderer_.Text(item.label, D2D1::RectF(band.left + 26, band.top, band.right - 4, band.bottom), theme_.textDim,
                           TextStyle::Small);
            continue;
        }
        const bool tree = item.section == kSectionComputer;
        const float textLeft = SidebarTextLeft(item, r);
        if (item.kind == SidebarItem::Kind::Hint) {
            renderer_.Text(item.label, D2D1::RectF(textLeft, r.top, r.right - 8, r.bottom), theme_.textDim,
                           TextStyle::Small);
            continue;
        }
        const bool selected = !current.Empty() && item.path == current;
        const bool hovered = (hover_.kind == HitKind::Sidebar || hover_.kind == HitKind::SidebarRemove ||
                              hover_.kind == HitKind::SidebarExpand) &&
                             hover_.index == row.item;
        if (selected) renderer_.FillRounded(r, 5, theme_.selection);
        else if (hovered) renderer_.FillRounded(r, 5, theme_.hover);

        if (tree && item.expandable) {   // nút ›/⌄ (mở / đóng nút cây)
            const D2D1_RECT_F chev = SidebarChevronRect(item, r);
            if (hover_.kind == HitKind::SidebarExpand && hover_.index == row.item) renderer_.FillRounded(chev, 4, theme_.hover);
            renderer_.Text(item.expanded ? Glyph::ChevronDown : Glyph::ChevronRight, chev, theme_.textDim, TextStyle::Icon);
        }
        const float iconLeft = textLeft - 8 - kIcon;
        const float iconTop = item.kind == SidebarItem::Kind::Drive ? r.top + 6 : r.top + (r.bottom - r.top - kIcon) / 2;
        const D2D1_RECT_F iconRect = D2D1::RectF(iconLeft, iconTop, iconLeft + kIcon, iconTop + kIcon);
        if (item.kind == SidebarItem::Kind::Workspace) {
            // Workspace: glyph (màu nhấn nếu là workspace đang mở trong cửa sổ này), số tab ở mép phải.
            const bool isCurrent = currentWorkspace_ && *currentWorkspace_ == item.workspaceId;
            renderer_.Text(Glyph::Workspace, D2D1::RectF(iconRect.left - 4, r.top, iconRect.right + 4, r.bottom),
                           isCurrent ? theme_.accent : theme_.textDim, TextStyle::Icon);
            const Workspace* w = workspaces_.Find(item.workspaceId);
            const std::wstring count = w ? std::to_wstring(w->tabs.size()) : std::wstring();
            renderer_.Text(item.label, D2D1::RectF(textLeft, r.top, r.right - 30, r.bottom), theme_.text);
            renderer_.Text(count, D2D1::RectF(r.right - 28, r.top, r.right - 8, r.bottom), theme_.textDim, TextStyle::Small);
            continue;
        }
        const Path& iconPath = item.kind == SidebarItem::Kind::Location && !item.location.iconPath.Empty()
                                   ? item.location.iconPath   // điện thoại / OneDrive: icon như Explorer
                                   : item.path;
        if (ID2D1Bitmap* icon = icons_->Icon(0, iconPath, Px(kIcon), renderer_)) renderer_.DrawBitmap(icon, iconRect);
        // Overlay của Shell (Dropbox, OneDrive...) như ở danh sách chính; This PC là mục ảo, không có overlay.
        if (item.kind != SidebarItem::Kind::ThisPc && !item.path.Empty())
            if (ID2D1Bitmap* overlay = icons_->Overlay(item.path, Px(kIcon), renderer_))
                renderer_.DrawBitmap(overlay, iconRect);

        if (item.kind != SidebarItem::Kind::Drive) {
            // "Gần đây": rê chuột → nút × để ẩn mục khỏi danh sách.
            const bool removable = item.kind == SidebarItem::Kind::Recent && hovered && !dropHover_;
            float textRight = removable ? SidebarRemoveRect(r).left - 2 : r.right - 8;
            // Vị trí chậm / không phản hồi (điện thoại qua Wi-Fi, share chết): dấu ở mép phải, chi tiết ở tooltip.
            const bool location = item.kind == SidebarItem::Kind::Location;
            if (location && item.location.connected && app_) {
                const IoDomainHealth health = app_->Vfs().DomainStatus(item.path).health;
                if (health != IoDomainHealth::Healthy) {
                    renderer_.Text(health == IoDomainHealth::Slow ? L"⋯" : L"⚠",
                                   D2D1::RectF(r.right - 26, r.top, r.right - 6, r.bottom), theme_.textDim,
                                   TextStyle::Center);
                    textRight = r.right - 28;
                }
            }
            renderer_.Text(item.label, D2D1::RectF(textLeft, r.top, textRight, r.bottom),
                           location && !item.location.connected ? theme_.textDim : theme_.text);
            if (removable) {
                const D2D1_RECT_F x = SidebarRemoveRect(r);
                if (hover_.kind == HitKind::SidebarRemove) renderer_.FillRounded(x, 4, theme_.hover);
                renderer_.Text(Glyph::Close, x, theme_.textDim, TextStyle::Icon);
            }
            continue;
        }

        // Ổ đĩa (nút cây): tên, thanh dung lượng mảnh bên dưới; dung lượng chi tiết ở tooltip.
        const DriveInfo& d = item.drive;
        renderer_.Text(item.label, D2D1::RectF(textLeft, r.top + 3, r.right - 8, r.top + 25), theme_.text);
        if (d.ready && d.totalBytes > 0) {
            const D2D1_RECT_F bar = D2D1::RectF(textLeft, r.top + 27, r.right - 10, r.top + 30);
            const double used = 1.0 - static_cast<double>(d.freeBytes) / static_cast<double>(d.totalBytes);
            renderer_.FillRounded(bar, 1.5f, theme_.progressTrack);
            D2D1_RECT_F fill = bar;
            fill.right = bar.left + (bar.right - bar.left) * static_cast<float>(std::clamp(used, 0.0, 1.0));
            renderer_.FillRounded(fill, 1.5f, used > 0.9 ? theme_.error : theme_.accent);
        }
    }
    renderer_.PopClip();
}

void MainWindow::PaintPane(PaneSide side) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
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
        const bool canUp = tab->currentPath.Parent().has_value() ||
                           (tab->currentPath.IsRoot() && tab->currentPath.Str().size() >= 2 && tab->currentPath.Str()[1] == ':');
        nav(L.navUp, Glyph::Up, HitKind::NavUp, canUp);

        PaintPathBox(side, *tab);
        // Nút Làm mới nằm trong ô địa chỉ: vẽ sau khi ô đã được tô.
        if (L.navRefresh.right > L.navRefresh.left) nav(L.navRefresh, Glyph::Refresh, HitKind::NavRefresh, true);
        PaintSearchBox(side, *tab);
        // Đang chờ liệt kê (ổ mạng, điện thoại...): thanh chạy mảnh ở mép dưới hàng điều hướng.
        if (ShowLoading(*tab)) {
            const float w = L.pathBox.right - L.pathBox.left;
            if (w > 40) {
                const float seg = std::max(40.0f, w / 4);
                const double phase = static_cast<double>(GetTickCount64() % 1400) / 1400.0;
                const float x = L.pathBox.left - seg + static_cast<float>(phase) * (w + seg);
                renderer_.PushClip(D2D1::RectF(L.pathBox.left, L.pathRow.top, L.pathBox.right, L.pathRow.bottom));
                renderer_.FillRounded(D2D1::RectF(x, L.pathBox.bottom + 1, x + seg, L.pathBox.bottom + 3), 1, theme_.accent);
                renderer_.PopClip();
            }
        }
    }

    // --- Thông báo lỗi / thư mục bị mất ---
    if (L.hasBanner && tab) {
        renderer_.Fill(L.banner, theme_.banner);
        const bool hasSecond = L.bannerParent.right > L.bannerParent.left;
        renderer_.Text(BannerText(*tab),
                       D2D1::RectF(L.banner.left + 10, L.banner.top,
                                   (hasSecond ? L.bannerParent.left : L.bannerClose.left) - 8, L.banner.bottom),
                       theme_.bannerText);
        auto button = [&](const D2D1_RECT_F& r, const std::wstring& label, bool enabled, HitKind kind) {
            const bool hovered = enabled && hover_.kind == kind && hover_.pane == side;
            renderer_.FillRounded(r, 4, hovered ? theme_.hover : theme_.button);
            renderer_.Text(label, r, enabled ? theme_.text : theme_.textDim, TextStyle::Center);
        };
        if (SlowLoading(*tab)) {
            button(L.bannerClose, L"Cancel", true, HitKind::BannerClose);   // Esc cũng huỷ
        } else if (tab->lost) {
            const ParentStatus ps = tab->lost->parentStatus;
            button(L.bannerParent, ps == ParentStatus::Checking ? L"Checking…" : L"Go to parent folder",
                   ps == ParentStatus::Available, HitKind::BannerParent);
            button(L.bannerClose, L"Close tab", tabs_->CanCloseTab(tab->id), HitKind::BannerClose);
        } else {
            if (hasSecond) button(L.bannerParent, L"Try again", true, HitKind::BannerParent);
            button(L.bannerClose, L"Close", true, HitKind::BannerClose);
        }
    }

    // --- Header cột (chế độ Chi tiết) ---
    if (!L.search && L.mode == ViewMode::Details && L.header.bottom > L.header.top) {
        renderer_.Fill(L.header, theme_.pane);
        if (tab) {
            renderer_.PushClip(D2D1::RectF(L.header.left, L.header.top, L.itemsRight, L.header.bottom));
            const SortSpec& s = tab->sort;
            const wchar_t* names[kColumnCount] = {L"Name", L"Type", L"Size", L"Date modified"};
            const SortColumn sorts[kColumnCount] = {SortColumn::Name, SortColumn::Extension, SortColumn::Size,
                                                    SortColumn::Modified};
            for (int c : L.cols) {
                std::wstring label = names[c];
                if (s.column == sorts[c]) label += s.descending ? L"  ▼" : L"  ▲";
                const bool hovered = hover_.pane == side && hover_.kind == HitKind::Header && hover_.index == static_cast<size_t>(c);
                const D2D1_RECT_F cell = D2D1::RectF(L.colLeft[c], L.header.top + 2, L.colRight[c], L.header.bottom - 2);
                if (hovered) renderer_.FillRounded(cell, 4, theme_.hover);
                const D2D1_RECT_F text = c == kColName   ? D2D1::RectF(cell.left + 26, cell.top, cell.right - 6, cell.bottom)
                                       : c == kColSize   ? D2D1::RectF(cell.left + 4, cell.top, cell.right - 10, cell.bottom)
                                                         : D2D1::RectF(cell.left + 10, cell.top, cell.right - 6, cell.bottom);
                renderer_.Text(label, text, theme_.textDim, c == kColSize ? TextStyle::Right : TextStyle::Small);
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

    // --- Danh sách (hoặc kết quả của ô tìm kiếm) ---
    renderer_.Fill(D2D1::RectF(L.bounds.left, L.list.top - (L.header.bottom > L.header.top ? 0 : 4), L.bounds.right, L.list.bottom),
                   theme_.pane);
    if (tab && L.search) PaintSearchResults(side, *tab);
    else if (tab) PaintItems(side, *tab);
    // Khung chọn đang kéo (rubber band).
    if (marquee_ && marquee_->active && marquee_->pane == side && tab && !L.search) {
        const D2D1_POINT_2F a = FromContent(L, marquee_->start);
        const D2D1_POINT_2F b = marquee_->mouse;
        const D2D1_RECT_F r = D2D1::RectF(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
        D2D1_COLOR_F fill = theme_.accent;
        fill.a = 0.16f;
        renderer_.PushClip(L.list);
        renderer_.Fill(r, fill);
        renderer_.Stroke(r, theme_.accent);
        renderer_.PopClip();
    }

    // --- Thanh trạng thái ---
    renderer_.Fill(L.status, theme_.pane);
    if (const PaneSearchState* st = tab && L.search ? ActivePaneSearch(*tab) : nullptr) {
        renderer_.Text(SearchStatusText(*st), D2D1::RectF(L.status.left + 12, L.status.top, L.status.right - 10, L.status.bottom),
                       theme_.textDim, TextStyle::Small);
    } else if (tab && tab->view.snapshot) {
        const DirectoryView& v = tab->view;
        size_t dirs = 0, files = 0;
        for (uint32_t i : v.order) (v.snapshot->entries[i].IsDirectory() ? dirs : files)++;
        std::wstring s = IsThisPcTab(*tab) ? CountText(dirs, L"drive")
                                           : CountText(dirs, L"folder") + L", " + CountText(files, L"file");
        if (!tab->selection.entries.empty()) {
            uint64_t bytes = 0;
            size_t selectedFiles = 0;
            for (uint32_t e : tab->selection.entries) {
                const FileEntry& fe = v.snapshot->entries[e];
                if (fe.IsDirectory()) continue;
                bytes += fe.size;
                ++selectedFiles;
            }
            s += L"   ·   " + std::to_wstring(tab->selection.entries.size()) + L" selected";
            if (selectedFiles > 0) s += L" (" + FormatSize(bytes) + L")";
        }
        if (!typeAhead_.empty() && GetTickCount64() - typeAheadTick_ < 1000) s += L"   ·   Find: " + typeAhead_;
        renderer_.Text(s, D2D1::RectF(L.status.left + 12, L.status.top, L.status.right - 10, L.status.bottom),
                       theme_.textDim, TextStyle::Small);
    } else if (tab && ShowLoading(*tab)) {
        renderer_.Text(L"Loading…", D2D1::RectF(L.status.left + 12, L.status.top, L.status.right, L.status.bottom),
                       theme_.textDim, TextStyle::Small);
    }
    renderer_.Line({L.status.left, L.status.top + 0.5f}, {L.status.right, L.status.top + 0.5f}, theme_.border);
}

void MainWindow::PaintPathBox(PaneSide side, const TabState& tab) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const bool paneActive = ActiveSide() == side;
    const bool hoverHere = hover_.pane == side;
    const bool hoverBox = hoverHere && (hover_.kind == HitKind::PathBar || hover_.kind == HitKind::Crumb ||
                                        hover_.kind == HitKind::CrumbChevron || hover_.kind == HitKind::CrumbOverflow);
    renderer_.FillRounded(L.pathBox, 5, theme_.chrome);
    if (hoverBox) renderer_.Stroke(Inset(L.pathBox, 0.5f, 0.5f), theme_.border, 1.0f);
    if (paneActive && dualPane_) renderer_.Stroke(L.pathBox, theme_.accent, 1.0f);

    if (L.pathBox.right - L.pathBox.left < 40) return;   // panel quá hẹp
    renderer_.PushClip(Inset(L.pathBox, 2, 0));
    const Path& shown = tab.currentPath.Empty() && tab.pendingNav ? tab.pendingNav->path : tab.currentPath;
    if (!shown.Empty())
        if (ID2D1Bitmap* icon = icons_->Icon(0, shown, Px(kIcon), renderer_)) renderer_.DrawBitmap(icon, L.pathIcon);

    if (!L.hiddenCrumbs.empty()) {
        if (hoverHere && hover_.kind == HitKind::CrumbOverflow) renderer_.FillRounded(L.crumbOverflow, 4, theme_.hover);
        renderer_.Text(L"«", L.crumbOverflow, theme_.textDim, TextStyle::Center);
    }
    for (size_t i = 0; i < L.crumbs.size(); ++i) {
        const auto& c = L.crumbs[i];
        const bool last = i + 1 == L.crumbs.size();
        const bool hotLabel = hoverHere && hover_.kind == HitKind::Crumb && hover_.index == i;
        const bool hotChevron = hoverHere && hover_.kind == HitKind::CrumbChevron && hover_.index == i;
        const bool menuOpen = crumbMenuOpen_ && crumbMenuOpen_->pane == side && crumbMenuOpen_->index == i;
        if (hotLabel) renderer_.FillRounded(c.rect, 4, theme_.hover);
        if (hotChevron || menuOpen) renderer_.FillRounded(c.chevron, 4, theme_.hover);
        const D2D1_COLOR_F color = last && paneActive ? theme_.text : theme_.textDim;
        renderer_.Text(c.label, D2D1::RectF(c.rect.left + kCrumbPad / 2, c.rect.top, c.rect.right - kCrumbPad / 2 + 2,
                                            c.rect.bottom),
                       color);
        renderer_.Text(menuOpen ? Glyph::ChevronDown : Glyph::ChevronRight, c.chevron, theme_.textDim, TextStyle::Icon);
    }
    renderer_.PopClip();
}

void MainWindow::PaintItemIcon(const TabState& tab, const FileEntry& e, const D2D1_RECT_F& box, float sizeDip,
                               bool thumbnail, float opacity) {
    const Path path = win32::ChildPath(tab.currentPath, tab.view.snapshot->Name(e));
    const uint32_t px = Px(sizeDip);
    bool drawn = false;
    if (thumbnail && !e.IsDirectory() && HasVisualThumbnail(tab.view.snapshot->Name(e))) {
        if (ID2D1Bitmap* thumb = icons_->Thumbnail(path, px, renderer_)) {
            renderer_.DrawBitmap(thumb, FitRect(thumb, box), opacity);
            drawn = true;
        }
    }
    if (!drawn) {
        if (ID2D1Bitmap* icon = icons_->Icon(e.iconClass, path, px, renderer_)) {
            renderer_.DrawBitmap(icon, box, opacity);
        } else {
            D2D1_COLOR_F placeholder = e.IsDirectory() ? Rgb(0xE8B94A, 0.9f) : Rgb(0x9A9A9A, 0.35f);
            placeholder.a *= opacity;
            renderer_.FillRounded(Inset(box, sizeDip / 16, sizeDip / 8), 2, placeholder);
        }
    }
    // Overlay của Shell (Dropbox, OneDrive, shortcut...) vẽ đè cùng cỡ.
    if (ID2D1Bitmap* overlay = icons_->Overlay(path, px, renderer_)) renderer_.DrawBitmap(overlay, box, opacity);
}

void MainWindow::PaintItems(PaneSide side, const TabState& tab) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const bool paneActive = ActiveSide() == side;
    const DirectoryView& view = tab.view;

    if (!view.snapshot) {
        if (ShowLoading(tab))
            renderer_.Text(L"Loading…", D2D1::RectF(L.list.left, L.list.top, L.list.right, L.list.top + 60),
                           theme_.textDim, TextStyle::Center);
        return;
    }
    if (view.RowCount() == 0) {
        renderer_.Text(tab.filter.text.empty() ? L"This folder is empty" : L"No matching items",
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
        const D2D1_RECT_F bg = L.mode == ViewMode::Details ? RowFillRect(L, r) : Inset(r, 2, 2);

        const bool selected = std::binary_search(sel.begin(), sel.end(), entryIndex);
        const bool focused = tab.selection.focus && *tab.selection.focus == entryIndex;
        if (selected) renderer_.FillRounded(bg, 4, paneActive ? theme_.selection : theme_.selectionInactive);
        else if (hover_.kind == HitKind::Item && hover_.pane == side && hover_.index == idx)
            renderer_.FillRounded(bg, 4, theme_.hover);
        if (focused && paneActive && (!selected || sel.size() > 1)) renderer_.Stroke(bg, theme_.accent, 1.0f);

        // Đang ở clipboard dạng "cắt" (Ctrl+X ở app này hay ở Explorer): vẽ mờ như File Explorer.
        const float alpha = IsCutItem(tab, e) ? kCutOpacity : 1.0f;
        auto fade = [alpha](D2D1_COLOR_F c) {
            c.a *= alpha;
            return c;
        };
        const std::wstring name = ItemLabel(tab, e);
        const D2D1_COLOR_F textColor = fade(e.IsHidden() ? theme_.textDim : theme_.text);
        const D2D1_COLOR_F dimColor = fade(theme_.textDim);
        if (L.drives) {
            PaintDriveTile(tab, e, r, textColor);
            continue;
        }
        switch (L.mode) {
        case ViewMode::Details: {
            for (int c : L.cols) {
                const float cl = L.colLeft[c], cr = L.colRight[c];
                switch (c) {
                case kColName: {
                    const float iy = r.top + (L.itemH - kIcon) / 2;
                    PaintItemIcon(tab, e, D2D1::RectF(cl + 4, iy, cl + 4 + kIcon, iy + kIcon), kIcon, false, alpha);
                    renderer_.Text(name, D2D1::RectF(cl + 26, r.top, cr - 6, r.bottom), textColor);
                    break;
                }
                case kColType:
                    renderer_.Text(TypeName(tab, e), D2D1::RectF(cl + 10, r.top, cr - 6, r.bottom), dimColor,
                                   TextStyle::Small);
                    break;
                case kColSize:
                    if (!e.IsDirectory())
                        renderer_.Text(FormatSize(e.size), D2D1::RectF(cl + 4, r.top, cr - 10, r.bottom), dimColor,
                                       TextStyle::Right);
                    break;
                case kColModified:
                    renderer_.Text(FormatTime(e.modifiedTime), D2D1::RectF(cl + 10, r.top, cr - 6, r.bottom), dimColor,
                                   TextStyle::Small);
                    break;
                default: break;
                }
            }
            break;
        }
        case ViewMode::List:
        case ViewMode::SmallIcons: {
            const float iy = r.top + (L.itemH - kIcon) / 2;
            PaintItemIcon(tab, e, D2D1::RectF(r.left + 6, iy, r.left + 6 + kIcon, iy + kIcon), kIcon, false, alpha);
            renderer_.Text(name, D2D1::RectF(r.left + 28, r.top, r.right - 6, r.bottom), textColor);
            break;
        }
        case ViewMode::LargeIcons: {
            const float cx = (r.left + r.right) / 2;
            const D2D1_RECT_F box = D2D1::RectF(cx - kLargeIcon / 2, r.top + 6, cx + kLargeIcon / 2, r.top + 6 + kLargeIcon);
            PaintItemIcon(tab, e, box, kLargeIcon, true, alpha);
            renderer_.Text(name, D2D1::RectF(r.left + 4, r.top + kLargeIcon + 10, r.right - 4, r.bottom - 4), textColor,
                           TextStyle::CenterWrap);
            break;
        }
        }
    }
    renderer_.PopClip();

    if (L.hasScroll) renderer_.FillRounded(L.scrollThumb, 3, theme_.scrollThumb);
}

// Ô ổ đĩa trong This PC (giống "Devices and drives" của Explorer): icon lớn, tên, thanh dung lượng, "x free of y".
void MainWindow::PaintDriveTile(const TabState& tab, const FileEntry& e, const D2D1_RECT_F& r, D2D1_COLOR_F textColor) {
    const Path root = win32::ChildPath(tab.currentPath, tab.view.snapshot->Name(e));
    const float iy = r.top + (r.bottom - r.top - kDriveIcon) / 2;
    PaintItemIcon(tab, e, D2D1::RectF(r.left + 10, iy, r.left + 10 + kDriveIcon, iy + kDriveIcon), kDriveIcon, false);
    const float tx = r.left + 60, tr = r.right - 12;
    renderer_.Text(ItemLabel(tab, e), D2D1::RectF(tx, r.top + 6, tr, r.top + 28), textColor);
    const DriveInfo* d = DriveFor(root);
    if (d && d->ready && d->totalBytes > 0) {
        const D2D1_RECT_F bar = D2D1::RectF(tx, r.top + 32, tr, r.top + 38);
        const double used = 1.0 - static_cast<double>(d->freeBytes) / static_cast<double>(d->totalBytes);
        renderer_.FillRounded(bar, 3, theme_.progressTrack);
        D2D1_RECT_F fill = bar;
        fill.right = bar.left + (bar.right - bar.left) * static_cast<float>(std::clamp(used, 0.0, 1.0));
        renderer_.FillRounded(fill, 3, used > 0.9 ? theme_.error : theme_.accent);
        renderer_.Text(FormatSize(d->freeBytes) + L" free of " + FormatSize(d->totalBytes),
                       D2D1::RectF(tx, r.top + 40, tr, r.bottom - 2), theme_.textDim, TextStyle::Small);
    } else {
        renderer_.Text(d && !d->ready ? L"Not ready" : TypeName(tab, e), D2D1::RectF(tx, r.top + 32, tr, r.bottom - 6),
                       theme_.textDim, TextStyle::Small);
    }
}

void MainWindow::PaintPreview() {
    previewTextRect_ = D2D1_RECT_F{};   // chỉ có giá trị khi frame này vẽ văn bản (dùng cho hit-test)
    previewPlay_ = previewPlayThumb_ = previewPlayPause_ = previewSeek_ = previewMute_ = previewMediaBox_ =
        D2D1_RECT_F{};
    previewMediaPath_ = Path();
    previewMediaKind_ = MediaPreview::Kind::None;
    // Đang phát mà frame này không còn hiện file đó (đổi mục chọn, đóng panel...): dừng.
    struct MediaGuard {
        MainWindow* w;
        ~MediaGuard() {
            if (w->media_ && w->media_->IsOpen() && !(w->media_->CurrentPath() == w->previewMediaPath_))
                w->media_->Stop();
        }
    } mediaGuard{this};
    if (!showPreview_) return;
    renderer_.Fill(previewArea_, theme_.pane);
    const bool splitterHot = previewDrag_ || hover_.kind == HitKind::PreviewSplitter;
    renderer_.Line({previewArea_.left - 0.5f, previewArea_.top}, {previewArea_.left - 0.5f, previewArea_.bottom},
                   splitterHot ? theme_.accent : theme_.border, splitterHot ? 2.0f : 1.0f);
    const D2D1_RECT_F inner = Inset(previewArea_, 16, 16);
    const TabState* tab = ActiveTab();
    auto message = [&](const std::wstring& text) {
        renderer_.Text(text, D2D1::RectF(inner.left, inner.top + 40, inner.right, inner.top + 120), theme_.textDim,
                       TextStyle::CenterWrap);
    };
    if (!tab || !tab->view.snapshot) {
        message(L"Select an item to preview");
        return;
    }
    if (ActivePaneSearch(*tab)) {
        message(L"Preview isn't available for search results.\nOpen the file location (Ctrl+Enter) to preview it.");
        return;
    }
    const DirectorySnapshot& snap = *tab->view.snapshot;
    const auto& sel = tab->selection.entries;
    if (sel.size() > 1) {
        uint64_t bytes = 0;
        for (uint32_t i : sel) bytes += snap.entries[i].size;
        message(CountText(sel.size(), L"item") + L" selected\n" + FormatSize(bytes));
        return;
    }
    std::optional<uint32_t> entry;
    if (sel.size() == 1) entry = sel[0];
    else if (tab->selection.focus) entry = tab->selection.focus;
    if (!entry || *entry >= snap.entries.size()) {
        message(L"Select an item to preview");
        return;
    }

    const FileEntry& e = snap.entries[*entry];
    const Path path = win32::ChildPath(tab->currentPath, snap.Name(e));
    const float boxW = inner.right - inner.left;
    D2D1_RECT_F imageBox = D2D1::RectF(inner.left, inner.top, inner.right, inner.top + std::min(boxW, 240.0f));
    float metaTop = imageBox.bottom + 16;
    bool drawn = false;

    if (!e.IsDirectory()) {
        const uint32_t px = std::min<uint32_t>(1024, (Px(boxW) + 63) / 64 * 64);   // làm tròn để dùng lại cache
        // Video / ảnh động: chỉ vẽ thumbnail kèm nút Play (nhẹ); bấm Play mới phát ngay tại đây.
        previewMediaKind_ = MediaPreview::KindFor(snap.Name(e));
        if (previewMediaKind_ != MediaPreview::Kind::None) previewMediaPath_ = path;
        if (media_ && media_->IsOpen(path)) {
            const MediaPreview::State st = media_->GetState();
            const bool video = media_->CurrentKind() == MediaPreview::Kind::Video;
            if (video) renderer_.FillRounded(imageBox, 6, Rgb(0x000000));
            const D2D1_COLOR_F onBox = video ? Rgb(0xE6E6E6) : theme_.textDim;
            if (ID2D1Bitmap* frame = media_->Frame(renderer_.Context(), renderer_.DeviceGeneration())) {
                renderer_.DrawBitmap(frame, FitRect(frame, imageBox));
            } else if (!st.failed) {
                if (ID2D1Bitmap* thumb = icons_->Thumbnail(path, px, renderer_))   // chờ khung đầu: giữ ảnh cũ
                    renderer_.DrawBitmap(thumb, FitRect(thumb, imageBox), 0.6f);
                if (st.loading || !st.hasVideo)
                    renderer_.Text(st.hasVideo ? L"Loading…" : L"Audio only", imageBox, onBox, TextStyle::Center);
            }
            if (st.failed)
                renderer_.Text(st.error, Inset(imageBox, 12, 12), onBox, TextStyle::CenterWrap);
            if (media_->IsOpen(path)) {   // Frame() có thể vừa dừng (mất thiết bị)
                previewMediaBox_ = imageBox;
                // Thanh điều khiển: [▶/⏸] [──●──────] 0:12 / 1:30 [🔊]
                const float barTop = imageBox.bottom + 8, barH = 28;
                auto button = [&](D2D1_RECT_F& rect, const D2D1_RECT_F& r, const wchar_t* glyph, HitKind kind) {
                    rect = r;
                    if (hover_.kind == kind) renderer_.FillRounded(r, 4, theme_.hover);
                    renderer_.Text(glyph, r, theme_.text, TextStyle::Icon);
                };
                button(previewPlayPause_, D2D1::RectF(inner.left, barTop, inner.left + barH, barTop + barH),
                       st.playing ? L"\uE769" : L"\uE768", HitKind::PreviewPlayPause);   // Pause / Play
                float right = inner.right;
                if (video) {
                    button(previewMute_, D2D1::RectF(right - barH, barTop, right, barTop + barH),
                           st.muted ? L"\uE74F" : L"\uE767", HitKind::PreviewMute);   // Mute / Volume
                    right -= barH + 6;
                    const std::wstring time = Clock(st.position) + L" / " + Clock(st.duration);
                    const float tw = renderer_.MeasureText(time, TextStyle::Small) + 2;
                    renderer_.Text(time, D2D1::RectF(right - tw, barTop, right, barTop + barH), theme_.textDim,
                                   TextStyle::Small);
                    right -= tw + 10;
                    const float left = inner.left + barH + 8;
                    if (right - left > 20) {
                        previewSeek_ = D2D1::RectF(left, barTop, right, barTop + barH);
                        const float cy = barTop + barH / 2;
                        renderer_.FillRounded(D2D1::RectF(left, cy - 2, right, cy + 2), 2, theme_.progressTrack);
                        const float ratio = st.duration > 0
                                                ? static_cast<float>(std::clamp(st.position / st.duration, 0.0, 1.0))
                                                : 0.0f;
                        const float kx = left + (right - left) * ratio;
                        renderer_.FillRounded(D2D1::RectF(left, cy - 2, kx, cy + 2), 2, theme_.accent);
                        const float k = hover_.kind == HitKind::PreviewSeek || mediaSeeking_ ? 7.0f : 5.0f;
                        renderer_.FillRounded(D2D1::RectF(kx - k, cy - k, kx + k, cy + k), k, theme_.accent);
                    }
                } else if (st.frameCount > 0) {
                    const std::wstring text = L"Frame " + std::to_wstring(st.frame + 1) + L" / " +
                                              std::to_wstring(st.frameCount) + (st.allFrames ? L"" : L"…");
                    renderer_.Text(text, D2D1::RectF(inner.left + barH + 8, barTop, right, barTop + barH),
                                   theme_.textDim, TextStyle::Small);
                }
                metaTop = barTop + barH + 14;
                drawn = true;
            }
        } else if (ID2D1Bitmap* thumb = icons_->Thumbnail(path, px, renderer_)) {
            renderer_.DrawBitmap(thumb, FitRect(thumb, imageBox));
            drawn = true;
        } else if (icons_->ThumbnailUnavailable(path, px) && (e.flags & EntryFlag_Offline)) {
            // Placeholder của cloud / điện thoại: đọc để xem trước = tải cả file về. Chỉ làm khi người dùng mở file.
            renderer_.FillRounded(imageBox, 6, theme_.chrome);
            renderer_.Text(L"This file isn't on this PC yet.\nOpen it to download it.", Inset(imageBox, 12, 12),
                           theme_.textDim, TextStyle::CenterWrap);
            drawn = true;
        } else if (icons_->ThumbnailUnavailable(path, px)) {
            // Shell không có thumbnail cho SVG (trừ khi cài thêm, ví dụ PowerToys): tự vẽ bằng Direct2D.
            const std::string_view name = snap.Name(e);
            const bool svg = name.size() > 4 && _stricmp(std::string(name.substr(name.size() - 4)).c_str(), ".svg") == 0;
            if (svg) {
                if (!previewSvg_ || !(previewSvg_->path == path)) LoadPreviewSvg(path);
                PreviewSvg& s = *previewSvg_;
                if (!s.loading && !s.failed) {
                    if (!s.doc || s.deviceGeneration != renderer_.DeviceGeneration()) {
                        s.doc = renderer_.CreateSvg(s.bytes);
                        s.deviceGeneration = renderer_.DeviceGeneration();
                        if (!s.doc) s.failed = true;   // hệ thống không hỗ trợ / SVG lỗi: xem như văn bản
                    }
                    if (s.doc) {
                        renderer_.PushClip(imageBox);
                        renderer_.DrawSvg(s.doc.Get(), Inset(imageBox, 4, 4));
                        renderer_.PopClip();
                        drawn = true;
                    }
                }
            }
            // Không có thumbnail: thử xem nội dung văn bản (chọn được, Ctrl+C, cuộn bằng con lăn).
            if (!drawn && (!svg || (previewSvg_ && !previewSvg_->loading))) {
                if (!previewText_ || !(previewText_->path == path)) LoadPreviewText(path);
                if (previewText_ && previewText_->path == path && !previewText_->loading && !previewText_->binary &&
                    !previewText_->text.empty()) {
                    const float noteH = previewText_->truncated ? 22.0f : 0.0f;
                    const D2D1_RECT_F textBox = D2D1::RectF(inner.left, inner.top, inner.right,
                                                            std::max(inner.top + 120, inner.bottom - 130 - noteH));
                    renderer_.FillRounded(textBox, 6, theme_.chrome);
                    const D2D1_RECT_F clip = Inset(textBox, 8, 8);
                    const float layoutW = std::max(20.0f, clip.right - clip.left - 8);   // chừa chỗ thanh cuộn
                    if (!previewLayout_ || previewLayoutW_ != layoutW) {
                        previewLayout_ = renderer_.CreateTextLayout(previewText_->text, TextStyle::Mono, layoutW);
                        previewLayoutW_ = layoutW;
                    }
                    if (previewLayout_) {
                        DWRITE_TEXT_METRICS m{};
                        previewLayout_->GetMetrics(&m);
                        const float viewH = clip.bottom - clip.top;
                        previewMaxScroll_ = std::max(0.0f, m.height - viewH + 4);
                        previewScroll_ = std::clamp(previewScroll_, 0.0f, previewMaxScroll_);
                        previewTextOrigin_ = D2D1::Point2F(clip.left + 2, clip.top - previewScroll_);
                        previewTextRect_ = clip;
                        renderer_.PushClip(clip);
                        const UINT32 a = std::min(previewSelAnchor_, previewSelCaret_);
                        const UINT32 b = std::max(previewSelAnchor_, previewSelCaret_);
                        if (b > a) {
                            UINT32 count = 0;
                            previewLayout_->HitTestTextRange(a, b - a, previewTextOrigin_.x, previewTextOrigin_.y,
                                                             nullptr, 0, &count);
                            std::vector<DWRITE_HIT_TEST_METRICS> hm(count);
                            if (count && SUCCEEDED(previewLayout_->HitTestTextRange(
                                             a, b - a, previewTextOrigin_.x, previewTextOrigin_.y, hm.data(), count,
                                             &count))) {
                                const D2D1_COLOR_F selColor = previewFocus_ ? theme_.selection : theme_.hover;
                                for (UINT32 i = 0; i < count; ++i)
                                    renderer_.Fill(D2D1::RectF(hm[i].left, hm[i].top,
                                                               hm[i].left + std::max(hm[i].width, 4.0f),
                                                               hm[i].top + hm[i].height),
                                                   selColor);
                            }
                        }
                        renderer_.DrawTextLayout(previewLayout_.Get(), previewTextOrigin_, theme_.text);
                        renderer_.PopClip();
                        if (previewMaxScroll_ > 0) {   // thanh cuộn mảnh
                            const float thumbH = std::max(24.0f, viewH * viewH / (viewH + previewMaxScroll_));
                            const float top = clip.top + (viewH - thumbH) * (previewScroll_ / previewMaxScroll_);
                            renderer_.FillRounded(D2D1::RectF(clip.right - 3, top, clip.right, top + thumbH), 1.5f,
                                                  theme_.textDim);
                        }
                    }
                    metaTop = textBox.bottom + 14;
                    if (previewText_->truncated) {
                        renderer_.Text(L"Showing the beginning of the file (" + FormatSize(previewText_->fileSize) + L")",
                                       D2D1::RectF(inner.left + 2, textBox.bottom + 4, inner.right, textBox.bottom + 22),
                                       theme_.textDim, TextStyle::Small);
                        metaTop += noteH;
                    }
                    drawn = true;
                }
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
    // Nút Play (chưa phát): ô vuông ngay dưới ảnh, đúng chỗ nút phát/tạm dừng của thanh điều khiển
    // lúc đang phát, nên bố cục không nhảy khi bắt đầu phát. Bấm vào ảnh cũng phát.
    if (previewMediaKind_ != MediaPreview::Kind::None && !(media_ && media_->IsOpen(path))) {
        constexpr float barH = 28;
        const float barTop = metaTop - 8;   // metaTop mặc định = đáy ảnh + 16
        previewPlay_ = D2D1::RectF(inner.left, barTop, inner.left + barH, barTop + barH);
        previewPlayThumb_ = previewTextRect_.right > previewTextRect_.left ? D2D1_RECT_F{} : imageBox;
        renderer_.FillRounded(previewPlay_, 4, hover_.kind == HitKind::PreviewPlay ? theme_.hover : theme_.button);
        renderer_.Text(L"\uE768", previewPlay_, theme_.text, TextStyle::Icon);
        metaTop = barTop + barH + 14;
    }

    // Thông tin.
    renderer_.Text(IsThisPcTab(*tab) ? ItemLabel(*tab, e) : win32::Widen(snap.Name(e)),
                   D2D1::RectF(inner.left, metaTop, inner.right, metaTop + 40), theme_.text, TextStyle::BoldWrap);
    float y = metaTop + 44;
    auto row = [&](const wchar_t* label, const std::wstring& value) {
        if (value.empty()) return;
        renderer_.Text(label, D2D1::RectF(inner.left, y, inner.left + 84, y + 20), theme_.textDim, TextStyle::Small);
        renderer_.Text(value, D2D1::RectF(inner.left + 84, y, inner.right, y + 20), theme_.text, TextStyle::Small);
        y += 22;
    };
    row(L"Type", TypeName(*tab, e));
    if (IsThisPcTab(*tab)) {
        if (const DriveInfo* d = DriveFor(path); d && d->ready) {
            row(L"Free", FormatSize(d->freeBytes));
            row(L"Total", FormatSize(d->totalBytes));
        }
        return;
    }
    if (!e.IsDirectory()) row(L"Size", FormatSize(e.size) + L" (" + CountText(static_cast<size_t>(e.size), L"byte") + L")");
    row(L"Modified", FormatTime(e.modifiedTime));
}

void MainWindow::PaintJobs() {
    if (jobLayout_.empty()) return;
    renderer_.Fill(jobsArea_, theme_.chrome);
    renderer_.Line({jobsArea_.left, jobsArea_.top + 0.5f}, {jobsArea_.right, jobsArea_.top + 0.5f}, theme_.border);
    for (size_t i = 0; i < jobLayout_.size(); ++i) {
        const JobLayout& L = jobLayout_[i];
        const JobProgress& j = jobSnapshot_[L.snap];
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
    // Hết job: timer không còn chạy nên cập nhật (đóng) hộp thoại tiến độ ngay tại đây.
    if (!anyActive && progress_.Visible()) UpdateProgressDialog();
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
        else if (workspacesEnabled_ && Contains(workspaceButton_, x, y)) hit.kind = HitKind::WorkspaceSave;
        else if (Contains(appIcon_, x, y)) hit.kind = HitKind::AppIcon;
        else hit.kind = HitKind::Caption;
        if (hit.kind != HitKind::Caption) return hit;

        for (int s = 0; s < 2; ++s) {
            const PaneLayout& L = layout_[s];
            if (L.visible && L.tabCount >= 2 && Contains(L.tabList, x, y)) {
                hit.pane = static_cast<PaneSide>(s);
                hit.kind = HitKind::TabList;
                return hit;
            }
        }
        for (int s = 0; s < 2; ++s) {
            const PaneLayout& L = layout_[s];
            if (!L.visible || !Contains(L.tabStrip, x, y)) continue;
            hit.pane = static_cast<PaneSide>(s);
            for (size_t i = 0; i < 2; ++i) {
                if (!Contains(L.tabScroll[i], x, y)) continue;
                hit.kind = HitKind::TabScroll;   // kể cả khi mờ: không thành vùng kéo / nháy đúp phóng to cửa sổ
                hit.index = i;
                return hit;
            }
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
            const SidebarItem& item = sidebarItems_[row.item];
            if (item.kind == SidebarItem::Kind::Hint) break;
            if (item.kind == SidebarItem::Kind::Header) {
                hit.kind = HitKind::SidebarSection;
                hit.index = static_cast<size_t>(item.section);
            } else {
                hit.kind = item.kind == SidebarItem::Kind::Recent && Contains(SidebarRemoveRect(row.rect), x, y)
                               ? HitKind::SidebarRemove
                               : HitKind::Sidebar;
                if (item.section == kSectionComputer && item.expandable &&
                    Contains(SidebarChevronRect(item, row.rect), x, y))
                    hit.kind = HitKind::SidebarExpand;
                hit.index = row.item;
            }
            return hit;
        }
        return hit;
    }

    // Vạch chia panel xem trước: kiểm tra trước vùng panel và vùng xem trước.
    if (showPreview_ && std::fabs(x - previewArea_.left) <= kSplitterHalf && y >= previewArea_.top &&
        y < previewArea_.bottom) {
        hit.kind = HitKind::PreviewSplitter;
        return hit;
    }

    if (showPreview_ && Contains(previewArea_, x, y)) {
        if (Contains(previewPlay_, x, y) || Contains(previewPlayThumb_, x, y)) hit.kind = HitKind::PreviewPlay;
        else if (Contains(previewPlayPause_, x, y) || Contains(previewMediaBox_, x, y)) hit.kind = HitKind::PreviewPlayPause;
        else if (Contains(previewSeek_, x, y)) hit.kind = HitKind::PreviewSeek;
        else if (Contains(previewMute_, x, y)) hit.kind = HitKind::PreviewMute;
        else hit.kind = previewLayout_ && Contains(previewTextRect_, x, y) ? HitKind::PreviewText : HitKind::Preview;
        return hit;
    }

    for (int s = 0; s < 2; ++s) {
        const PaneLayout& L = layout_[s];
        if (!L.visible || (!Contains(L.bounds, x, y) && !Contains(L.pathRow, x, y))) continue;
        hit.pane = static_cast<PaneSide>(s);
        hit.kind = HitKind::Pane;

        if (Contains(L.pathRow, x, y)) {
            if (Contains(L.searchClear, x, y)) hit.kind = HitKind::SearchClear;
            else if (Contains(L.searchBox, x, y)) hit.kind = HitKind::SearchBox;
            else if (Contains(L.navBack, x, y)) hit.kind = HitKind::NavBack;
            else if (Contains(L.navForward, x, y)) hit.kind = HitKind::NavForward;
            else if (Contains(L.navUp, x, y)) hit.kind = HitKind::NavUp;
            else if (Contains(L.navRefresh, x, y)) hit.kind = HitKind::NavRefresh;
            else if (Contains(L.pathBox, x, y)) {
                hit.kind = HitKind::PathBar;
                if (!L.hiddenCrumbs.empty() && Contains(L.crumbOverflow, x, y)) hit.kind = HitKind::CrumbOverflow;
                for (size_t i = 0; i < L.crumbs.size(); ++i) {
                    if (Contains(L.crumbs[i].rect, x, y)) hit.kind = HitKind::Crumb;
                    else if (Contains(L.crumbs[i].chevron, x, y)) hit.kind = HitKind::CrumbChevron;
                    else continue;
                    hit.index = i;
                    break;
                }
            }
            return hit;
        }
        if (L.hasBanner && Contains(L.banner, x, y)) {
            if (Contains(L.bannerParent, x, y)) hit.kind = HitKind::BannerParent;
            else if (Contains(L.bannerClose, x, y)) hit.kind = HitKind::BannerClose;
            return hit;
        }
        if (L.search) {   // kết quả của ô tìm kiếm
            if (Contains(L.searchType, x, y)) hit.kind = HitKind::SearchType;
            else if (Contains(L.searchDepth, x, y)) hit.kind = HitKind::SearchDepth;
            else if (Contains(L.list, x, y)) {
                hit.kind = HitKind::SearchEmpty;
                const auto* st = ActivePaneSearch(hit.pane);
                const size_t row = L.searchTop + static_cast<size_t>((y - L.list.top) / mainwindow::kSearchRowH);
                if (st && x >= L.searchCols[0] && x < L.searchCols[4] && row < st->search->Order().size()) {
                    hit.kind = HitKind::SearchItem;
                    hit.index = row;
                }
            }
            return hit;
        }
        if (L.mode == ViewMode::Details && Contains(L.header, x, y)) {
            for (int c : L.cols) {
                if (std::fabs(x - L.colRight[c]) <= 4 && L.colRight[c] <= L.itemsRight + 4) {
                    hit.kind = HitKind::HeaderDivider;
                    hit.index = static_cast<size_t>(c);
                    return hit;
                }
            }
            for (int c : L.cols) {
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
            // Chi tiết: phần trống bên phải các cột cũng là chỗ trống (bắt đầu khung chọn, menu nền).
            const bool pastColumns = L.mode == ViewMode::Details && !L.drives && !L.cols.empty() &&
                                     x >= L.colRight[L.cols.back()];
            if (auto index = IndexAt(hit.pane, x, y); index && !pastColumns) {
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
    return kMinColumn[std::clamp(column, 0, kColumnCount - 1)];
}
