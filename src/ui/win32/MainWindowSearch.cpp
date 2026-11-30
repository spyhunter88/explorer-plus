// MainWindow: ô tìm kiếm của panel (hàng điều hướng, ngay sau nút Làm mới) và danh sách kết quả thay cho danh sách
// thư mục khi tab có truy vấn. Việc tìm nằm ở core/PaneSearch.h (dùng chung với macOS); file này lo bố cục, vẽ,
// chuột / bàn phím và lệnh trên kết quả.
//
//   [←][→][↑] [ C: › Users › me ][⟳] [🔍 báo cáo        ×]
//   [All types ▾] [3 levels ▾]                     25 results
//   Name                    Folder           Size    Date modified
//   Báo cáo tháng 5.xlsx    Work\2026       24 KB    2026-05-31 17:02
//
// Truy vấn gắn với một tab: tab đi sang thư mục khác (kể cả mở một thư mục trong kết quả) thì truy vấn bị bỏ.

#include "MainWindow.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "DragDrop.h"
#include "Format.h"
#include "ShellIntegration.h"
#include "win32/Win32Util.h"

#include "MainWindowInternal.h"

using namespace mainwindow;

namespace {

constexpr float kSearchBoxMinW = 140;
constexpr float kSearchBoxMaxW = 280;
constexpr float kSearchBarH = 34;   // dải bộ lọc phía trên kết quả
constexpr float kSearchHeaderH = 28;
constexpr float kSearchIcon = 16;
constexpr size_t kTypeMenuMax = 40;   // số đuôi file tối đa trong menu lọc

constexpr int kDepthChoices[] = {0, 1, 2, 3, 5, 10, -1};

bool Contains(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

D2D1_RECT_F Inset(const D2D1_RECT_F& r, float dx, float dy) {
    return D2D1::RectF(r.left + dx, r.top + dy, r.right - dx, r.bottom - dy);
}

COLORREF ToColorRef(const D2D1_COLOR_F& c) {
    auto b = [](float v) { return static_cast<BYTE>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return RGB(b(c.r), b(c.g), b(c.b));
}

std::wstring DepthLabel(int depth) {
    if (depth < 0) return L"All subfolders";
    if (depth == 0) return L"This folder only";
    return depth == 1 ? L"1 level of subfolders" : std::to_wstring(depth) + L" levels of subfolders";
}

std::wstring DepthChip(int depth) {
    if (depth < 0) return L"All levels";
    if (depth == 0) return L"This folder";
    return depth == 1 ? L"1 level" : std::to_wstring(depth) + L" levels";
}

std::wstring ExtensionLabel(const Utf8& ext) {
    return ext.empty() ? std::wstring(L"No extension") : L"." + win32::Widen(ext);
}

std::wstring TypeChip(const SearchTypeFilter& f) {
    switch (f.kind) {
    case SearchTypeFilter::Kind::All: return L"All types";
    case SearchTypeFilter::Kind::Folders: return L"Folders";
    case SearchTypeFilter::Kind::Extension: return ExtensionLabel(f.extension);
    }
    return {};
}

// Thư mục chứa kết quả, tính từ thư mục đang tìm: "a\b"; ngay trong thư mục đó: "". Tìm trên nhiều gốc
// (This PC): đường dẫn đầy đủ.
std::wstring RelativeFolder(const Path& hit, const PaneSearch::Params& params) {
    const auto parent = hit.Parent();
    if (!parent) return {};
    if (params.roots.size() != 1) return DisplayPath(*parent);
    const Utf8& p = parent->Str();
    Utf8 root = params.roots[0].Str();
    if (SamePathCI(p, root)) return {};
    if (!root.empty() && root.back() != '/') root.push_back('/');
    if (p.size() <= root.size() || !SamePathCI(std::string_view(p).substr(0, root.size()), root))
        return DisplayPath(*parent);
    std::wstring rel = win32::Widen(std::string_view(p).substr(root.size()));
    std::replace(rel.begin(), rel.end(), L'/', L'\\');
    return rel;
}

const TabState* FindTab(const AppState& state, TabId id) {
    for (const PaneState& pane : state.panes)
        for (const TabState& t : pane.tabs)
            if (t.id == id) return &t;
    return nullptr;
}

} // namespace

// ---------------------------------------------------------------------------
// Tra cứu
// ---------------------------------------------------------------------------

MainWindow::PaneSearchState* MainWindow::ActivePaneSearch(const TabState& tab) {
    auto it = paneSearches_.find(tab.id);
    return it != paneSearches_.end() && it->second.search && it->second.search->Active() ? &it->second : nullptr;
}

const MainWindow::PaneSearchState* MainWindow::ActivePaneSearch(const TabState& tab) const {
    auto it = paneSearches_.find(tab.id);
    return it != paneSearches_.end() && it->second.search && it->second.search->Active() ? &it->second : nullptr;
}

const MainWindow::PaneSearchState* MainWindow::ActivePaneSearch(PaneSide side) const {
    const TabState* tab = tabs_ ? ActiveTab(side) : nullptr;
    return tab ? ActivePaneSearch(*tab) : nullptr;
}

std::optional<Path> MainWindow::SearchSelectedPath(const TabState& tab) const {
    const PaneSearchState* st = ActivePaneSearch(tab);
    if (!st || st->selected < 0) return std::nullopt;
    const auto& order = st->search->Order();
    if (static_cast<size_t>(st->selected) >= order.size()) return std::nullopt;
    return st->search->Hits()[order[static_cast<size_t>(st->selected)]].path;
}

std::vector<Path> MainWindow::CommandPaths(const TabState& tab) const {
    if (ActivePaneSearch(tab)) {
        if (auto p = SearchSelectedPath(tab)) return {*p};
        return {};
    }
    return SelectedPaths(tab);
}

// ---------------------------------------------------------------------------
// Vòng đời của truy vấn
// ---------------------------------------------------------------------------

void MainWindow::SyncPaneSearches() {
    if (!tabs_) return;
    for (auto it = paneSearches_.begin(); it != paneSearches_.end();) {
        const TabState* tab = FindTab(tabs_->State(), it->first);
        PaneSearch* s = it->second.search.get();
        bool drop = !tab;
        if (tab && s && s->Active() && !tab->currentPath.Empty() &&
            fs_.PathKey(tab->currentPath) != fs_.PathKey(s->CurrentParams().root))
            drop = true;   // tab đã đi thư mục khác
        if (!drop) {
            ++it;
            continue;
        }
        const TabId id = it->first;
        ++it;
        ClearPaneSearch(id);
        if (!tab) {   // tab đã đóng: luồng đã huỷ có thể còn chạy một lúc (ổ mạng) — join sau, không chặn UI
            auto node = paneSearches_.extract(id);
            if (node && node.mapped().search) retiredSearches_.push_back(std::move(node.mapped().search));
        }
    }
    std::erase_if(retiredSearches_, [](const std::unique_ptr<PaneSearch>& s) { return !s->Busy(); });
}

void MainWindow::ClearPaneSearch(TabId id) {
    auto it = paneSearches_.find(id);
    if (it == paneSearches_.end()) return;
    if (searchEditTab_ == id) {
        searchEditTab_.reset();
        searchEdit_.Hide();
    }
    if (it->second.search) it->second.search->Clear();
    it->second.text.clear();
    it->second.selected = -1;
    it->second.top = 0;
    if (searchDrag_) searchDrag_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ShutdownPaneSearches() {
    searchEdit_.Hide();
    searchEditTab_.reset();
    for (auto& [id, st] : paneSearches_)
        if (st.search) st.search->Shutdown();
    paneSearches_.clear();
    for (auto& s : retiredSearches_) s->Shutdown();
    retiredSearches_.clear();
}

void MainWindow::OnPaneSearchText(TabId id, const std::wstring& text) {
    auto& st = paneSearches_[id];
    st.text = text;
    st.selected = -1;
    st.top = 0;
    StartPaneSearch(id);
}

void MainWindow::StartPaneSearch(TabId id) {
    if (!tabs_) return;
    const TabState* tab = FindTab(tabs_->State(), id);
    auto it = paneSearches_.find(id);
    if (!tab || it == paneSearches_.end()) return;
    PaneSearchState& st = it->second;
    if (!st.search) {
        st.search = std::make_unique<PaneSearch>(
            host_, [] { return std::make_shared<Win32FileSystem>(); },
            [](std::string_view name) { return win32::SearchKey(name); });
        st.search->SetOnChanged([this] { InvalidateRect(hwnd_, nullptr, FALSE); });
    }
    const bool wasActive = st.search->Active();
    PaneSearch::Params p;
    p.root = tab->currentPath;
    if (IsThisPcTab(*tab)) p.roots = SearchableDriveRoots();
    p.query = win32::Narrow(st.text);
    p.maxDepth = searchDepth_;
    p.includeHidden = showHidden_;
    if (p.root.Empty() || (IsThisPcTab(*tab) && p.roots.empty())) {
        st.search->Clear();
        return;
    }
    st.search->Start(std::move(p));
    // Bắt đầu hiện kết quả: bỏ vùng chọn của danh sách bên dưới, để lệnh trên "mục đang chọn" (Delete, Ctrl+X,
    // nút trên toolbar) không chạm tới mục người dùng không còn thấy.
    if (!wasActive && st.search->Active()) tabs_->SetSelection(id, Selection{});
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::RestartPaneSearches() {
    for (auto& [id, st] : paneSearches_) {
        if (!st.search || !st.search->Active()) continue;
        st.selected = -1;
        st.top = 0;
        StartPaneSearch(id);
    }
}

void MainWindow::BeginPaneSearch(PaneSide side, std::wstring_view append) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return;
    edit_.Cancel();
    ActivatePane(side);
    ComputeLayout();
    const PaneLayout& L = layout_[static_cast<int>(side)];
    if (L.searchBox.right - L.searchBox.left < 40) return;
    const TabId id = tab->id;
    PaneSearchState& st = paneSearches_[id];
    if (!append.empty()) {
        st.text.append(append);
        OnPaneSearchText(id, st.text);
        ComputeLayout();
    }
    const float textLeft = L.searchBox.left + 30;
    const float textRight = (L.searchClear.right > L.searchClear.left ? L.searchClear.left : L.searchBox.right) - 4;
    const RECT px = ToPx(D2D1::RectF(textLeft, L.searchBox.top + 2, std::max(textLeft + 20, textRight), L.searchBox.bottom - 2));
    searchEditTab_ = id;
    SearchEdit::Callbacks cb;
    cb.changed = [this, id](const std::wstring& text) { OnPaneSearchText(id, text); };
    cb.key = [this, side](UINT vk, bool ctrl, bool shift) { return OnPaneSearchKey(side, vk, ctrl, shift, true); };
    cb.closed = [this, id] {
        if (searchEditTab_ == id) searchEditTab_.reset();
        InvalidateRect(hwnd_, nullptr, FALSE);
    };
    searchEdit_.Show(hwnd_, px, st.text, editFont_, ToColorRef(theme_.text), ToColorRef(theme_.chrome), std::move(cb));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Bố cục
// ---------------------------------------------------------------------------

// Ô tìm kiếm và nút Làm mới ở cuối hàng điều hướng. `right`: mép phải của hàng.
void MainWindow::LayoutSearchBox(PaneLayout& L, float right, float by0, float by1) {
    const float rowW = right - L.pathRow.left;
    const float boxW = rowW < 360 ? 0.0f : std::clamp(rowW * 0.3f, kSearchBoxMinW, kSearchBoxMaxW);
    if (boxW > 0) {
        L.searchBox = D2D1::RectF(right - 8 - boxW, by0, right - 8, by1);
        L.navRefresh = D2D1::RectF(L.searchBox.left - 38, by0, L.searchBox.left - 6, by1);
    } else {
        L.searchBox = D2D1::RectF(right, by0, right, by1);
        L.navRefresh = D2D1::RectF(right - 40, by0, right - 8, by1);
    }
    L.searchClear = D2D1::RectF(0, 0, 0, 0);
    const TabState* tab = tabs_ ? ActiveTab(static_cast<PaneSide>(&L == &layout_[1] ? 1 : 0)) : nullptr;
    if (boxW > 0 && tab) {
        auto it = paneSearches_.find(tab->id);
        if (it != paneSearches_.end() && !it->second.text.empty()) {
            const float cy = (by0 + by1) / 2;
            L.searchClear = D2D1::RectF(L.searchBox.right - 28, cy - 12, L.searchBox.right - 4, cy + 12);
        }
    }
}

void MainWindow::LayoutPaneSearch(PaneLayout& L, const TabState& tab, float top) {
    PaneSearchState* st = ActivePaneSearch(tab);
    L.search = st != nullptr;
    if (!st) return;
    const float left = L.bounds.left, right = L.bounds.right;
    float y = top;
    L.searchBar = D2D1::RectF(left, y, right, y + kSearchBarH);
    const float chipTop = y + 5, chipBottom = y + kSearchBarH - 5;
    const float typeW = renderer_.MeasureText(TypeChip(st->search->TypeFilter()), TextStyle::Small) + 34;
    const float depthW = renderer_.MeasureText(DepthChip(searchDepth_), TextStyle::Small) + 34;
    L.searchType = D2D1::RectF(left + 8, chipTop, left + 8 + typeW, chipBottom);
    L.searchDepth = D2D1::RectF(L.searchType.right + 6, chipTop, L.searchType.right + 6 + depthW, chipBottom);
    y += kSearchBarH;
    L.header = D2D1::RectF(left, y, right, y + kSearchHeaderH);
    y += kSearchHeaderH;
    L.list = D2D1::RectF(left, y, right, std::max(y, L.status.top));

    // Cột: Tên | Thư mục | Kích thước | Ngày sửa (bỏ dần cột phụ khi panel hẹp).
    const float x0 = left + 6, x1 = right - 14;   // chừa chỗ cho thanh cuộn
    const float avail = std::max(0.0f, x1 - x0);
    const float dateW = avail > 560 ? 140.0f : 0.0f;
    const float sizeW = avail > 420 ? 84.0f : 0.0f;
    const float rest = avail - dateW - sizeW;
    const float nameW = avail > 300 ? std::max(160.0f, rest * 0.55f) : rest;
    L.searchCols[0] = x0;
    L.searchCols[1] = std::min(x1, x0 + nameW);
    L.searchCols[2] = x1 - dateW - sizeW;
    L.searchCols[3] = x1 - dateW;
    L.searchCols[4] = x1;

    const size_t count = st->search->Order().size();
    L.searchVisible = std::max<size_t>(1, static_cast<size_t>((L.list.bottom - L.list.top) / kSearchRowH));
    const size_t maxTop = count > L.searchVisible ? count - L.searchVisible : 0;
    st->top = std::min(st->top, maxTop);
    L.searchTop = st->top;
}

// ---------------------------------------------------------------------------
// Vẽ
// ---------------------------------------------------------------------------

void MainWindow::PaintSearchBox(PaneSide side, const TabState& tab) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    if (L.searchBox.right - L.searchBox.left < 40) return;
    const bool editing = searchEditTab_ == tab.id && searchEdit_.Visible();
    const bool hovered = hover_.pane == side && (hover_.kind == HitKind::SearchBox || hover_.kind == HitKind::SearchClear);
    renderer_.FillRounded(L.searchBox, 5, theme_.chrome);
    if (editing) renderer_.Stroke(Inset(L.searchBox, 0.5f, 0.5f), theme_.accent, 1.0f);
    else if (hovered) renderer_.Stroke(Inset(L.searchBox, 0.5f, 0.5f), theme_.border, 1.0f);
    renderer_.Text(Glyph::Search, D2D1::RectF(L.searchBox.left + 6, L.searchBox.top, L.searchBox.left + 28, L.searchBox.bottom),
                   theme_.textDim, TextStyle::Icon);
    auto it = paneSearches_.find(tab.id);
    const std::wstring text = it != paneSearches_.end() ? it->second.text : std::wstring();
    if (!editing) {
        const float textRight = (L.searchClear.right > L.searchClear.left ? L.searchClear.left : L.searchBox.right) - 4;
        const D2D1_RECT_F r = D2D1::RectF(L.searchBox.left + 32, L.searchBox.top, textRight, L.searchBox.bottom);
        renderer_.PushClip(r);
        if (text.empty()) renderer_.Text(L"Search " + TabTitle(tab.currentPath), r, theme_.textDim, TextStyle::Small);
        else renderer_.Text(text, r, theme_.text);
        renderer_.PopClip();
    }
    if (L.searchClear.right > L.searchClear.left) {
        if (hover_.pane == side && hover_.kind == HitKind::SearchClear) renderer_.FillRounded(L.searchClear, 4, theme_.hover);
        renderer_.Text(Glyph::Close, L.searchClear, theme_.textDim, TextStyle::Icon);
    }
}

std::wstring MainWindow::SearchStatusText(const PaneSearchState& st) const {
    const PaneSearch& s = *st.search;
    std::wstring text = CountText(s.Hits().size(), L"result");
    if (!s.Hits().empty())
        text += L" (" + CountText(s.FolderCount(), L"folder") + L", " + CountText(s.FileCount(), L"file") + L")";
    if (s.TypeFilter() != SearchTypeFilter::All())
        text += L"   ·   " + std::to_wstring(s.Order().size()) + L" shown";
    if (s.Running()) {
        text += L"   ·   Searching… " + CountText(static_cast<size_t>(s.Progress().foldersScanned), L"folder") + L" scanned";
    } else if (s.End() == SearchEnd::LimitReached) {
        text += L"   ·   Stopped at " + std::to_wstring(s.CurrentParams().maxResults) + L" results";
    }
    return text;
}

void MainWindow::PaintSearchResults(PaneSide side, const TabState& tab) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const PaneSearchState* st = ActivePaneSearch(tab);
    if (!st) return;
    const PaneSearch& s = *st->search;
    const bool paneActive = ActiveSide() == side;

    // --- Dải bộ lọc ---
    renderer_.Fill(L.searchBar, theme_.pane);
    auto chip = [&](const D2D1_RECT_F& r, const std::wstring& label, HitKind kind, bool on) {
        const bool hot = hover_.pane == side && hover_.kind == kind;
        renderer_.FillRounded(r, 4, hot ? theme_.hover : theme_.button);
        if (on) renderer_.Stroke(Inset(r, 0.5f, 0.5f), theme_.accent, 1.0f);
        renderer_.Text(label, D2D1::RectF(r.left + 10, r.top, r.right - 22, r.bottom), theme_.text, TextStyle::Small);
        renderer_.Text(Glyph::ChevronDown, D2D1::RectF(r.right - 22, r.top, r.right - 6, r.bottom), theme_.textDim,
                       TextStyle::Icon);
    };
    chip(L.searchType, TypeChip(s.TypeFilter()), HitKind::SearchType, s.TypeFilter() != SearchTypeFilter::All());
    chip(L.searchDepth, DepthChip(searchDepth_), HitKind::SearchDepth, false);
    renderer_.Text(s.Running() ? L"Searching…" : CountText(s.Order().size(), L"result"),
                   D2D1::RectF(L.searchDepth.right + 12, L.searchBar.top, L.searchBar.right - 12, L.searchBar.bottom),
                   theme_.textDim, TextStyle::Right);

    // --- Header ---
    renderer_.Fill(L.header, theme_.pane);
    const wchar_t* names[4] = {L"Name", L"Folder", L"Size", L"Date modified"};
    for (int c = 0; c < 4; ++c) {
        const float cl = L.searchCols[c], cr = L.searchCols[c + 1];
        if (cr - cl < 20) continue;
        const D2D1_RECT_F r = c == 0   ? D2D1::RectF(cl + 26, L.header.top, cr - 6, L.header.bottom)
                            : c == 2   ? D2D1::RectF(cl + 4, L.header.top, cr - 10, L.header.bottom)
                                       : D2D1::RectF(cl + 10, L.header.top, cr - 6, L.header.bottom);
        renderer_.Text(names[c], r, theme_.textDim, c == 2 ? TextStyle::Right : TextStyle::Small);
    }
    renderer_.Line({L.header.left, L.header.bottom - 0.5f}, {L.header.right, L.header.bottom - 0.5f}, theme_.border);

    // --- Hàng ---
    renderer_.Fill(L.list, theme_.pane);
    const auto& order = s.Order();
    const auto& hits = s.Hits();
    if (order.empty()) {
        std::wstring msg;
        if (s.Running()) msg = L"Searching…";
        else if (!hits.empty()) msg = L"No " + TypeChip(s.TypeFilter()) + L" items in the results";
        else msg = L"No items match \u201C" + st->text + L"\u201D";
        renderer_.Text(msg, D2D1::RectF(L.list.left, L.list.top, L.list.right, L.list.top + 60), theme_.textDim,
                       TextStyle::Center);
        return;
    }
    renderer_.PushClip(L.list);
    const size_t last = std::min(order.size(), L.searchTop + L.searchVisible + 1);
    for (size_t row = L.searchTop; row < last; ++row) {
        const SearchHit& h = hits[order[row]];
        const float top = L.list.top + static_cast<float>(row - L.searchTop) * kSearchRowH;
        const D2D1_RECT_F r = D2D1::RectF(L.searchCols[0], top, L.searchCols[4], top + kSearchRowH);
        const bool selected = static_cast<long>(row) == st->selected;
        if (selected) renderer_.FillRounded(Inset(r, 0, 1), 4, paneActive ? theme_.selection : theme_.selectionInactive);
        else if (hover_.kind == HitKind::SearchItem && hover_.pane == side && hover_.index == row)
            renderer_.FillRounded(Inset(r, 0, 1), 4, theme_.hover);

        const bool folder = IsFolderHit(h);
        const D2D1_COLOR_F textColor = (h.flags & EntryFlag_Hidden) ? theme_.textDim : theme_.text;
        const float iy = top + (kSearchRowH - kSearchIcon) / 2;
        const D2D1_RECT_F iconBox = D2D1::RectF(L.searchCols[0] + 4, iy, L.searchCols[0] + 4 + kSearchIcon, iy + kSearchIcon);
        if (ID2D1Bitmap* icon = icons_->Icon(h.iconClass, h.path, Px(kSearchIcon), renderer_))
            renderer_.DrawBitmap(icon, iconBox);
        else
            renderer_.FillRounded(Inset(iconBox, 1, 2), 2, folder ? Rgb(0xE8B94A, 0.9f) : Rgb(0x9A9A9A, 0.35f));
        renderer_.Text(DisplayName(h.path.FileName(), folder),
                       D2D1::RectF(L.searchCols[0] + 26, top, L.searchCols[1] - 6, top + kSearchRowH), textColor);
        if (L.searchCols[2] - L.searchCols[1] > 20)
            renderer_.Text(RelativeFolder(h.path, s.CurrentParams()),
                           D2D1::RectF(L.searchCols[1] + 10, top, L.searchCols[2] - 6, top + kSearchRowH), theme_.textDim,
                           TextStyle::Small);
        if (L.searchCols[3] - L.searchCols[2] > 20 && !h.directory)
            renderer_.Text(FormatSize(h.size), D2D1::RectF(L.searchCols[2] + 4, top, L.searchCols[3] - 10, top + kSearchRowH),
                           theme_.textDim, TextStyle::Right);
        if (L.searchCols[4] - L.searchCols[3] > 20)
            renderer_.Text(FormatTime(h.modifiedTime),
                           D2D1::RectF(L.searchCols[3] + 10, top, L.searchCols[4] - 6, top + kSearchRowH), theme_.textDim,
                           TextStyle::Small);
    }
    renderer_.PopClip();

    // Thanh cuộn (chỉ chỉ báo vị trí; cuộn bằng con lăn / phím).
    if (order.size() > L.searchVisible) {
        const float trackTop = L.list.top + 2, trackH = L.list.bottom - L.list.top - 4;
        const float thumbH = std::max(24.0f, trackH * static_cast<float>(L.searchVisible) / static_cast<float>(order.size()));
        const float maxTop = static_cast<float>(order.size() - L.searchVisible);
        const float t = trackTop + (trackH - thumbH) * static_cast<float>(L.searchTop) / maxTop;
        renderer_.FillRounded(D2D1::RectF(L.list.right - 9, t, L.list.right - 4, t + thumbH), 2.5f, theme_.scrollThumb);
    }
}

// ---------------------------------------------------------------------------
// Chuột / bàn phím
// ---------------------------------------------------------------------------

void MainWindow::SelectSearchRow(PaneSide side, long row) {
    const TabState* tab = ActiveTab(side);
    PaneSearchState* st = tab ? ActivePaneSearch(*tab) : nullptr;
    if (!st) return;
    const long count = static_cast<long>(st->search->Order().size());
    if (count == 0) return;
    st->selected = std::clamp(row, 0L, count - 1);
    ComputeLayout();
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const size_t sel = static_cast<size_t>(st->selected);
    if (sel < st->top) st->top = sel;
    else if (sel >= st->top + L.searchVisible) st->top = sel + 1 - L.searchVisible;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::OpenSearchResult(PaneSide side, bool reveal, bool inNewTab) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return;
    const PaneSearchState* st = ActivePaneSearch(*tab);
    if (!st || st->selected < 0 || static_cast<size_t>(st->selected) >= st->search->Order().size()) return;
    const SearchHit hit = st->search->Hits()[st->search->Order()[static_cast<size_t>(st->selected)]];
    const TabId id = tab->id;
    if (reveal) {   // thư mục chứa, chọn sẵn mục (tab đi nơi khác → truy vấn tự bỏ)
        const auto parent = hit.path.Parent();
        if (!parent) return;
        if (inNewTab) {
            const TabId nt = OpenTab(side, *parent, true);
            ExpectSelection(nt, Utf8(hit.path.FileName()), *parent);
        } else {
            tabs_->Navigate(id, *parent);
            ExpectSelection(id, Utf8(hit.path.FileName()), *parent);
        }
        return;
    }
    if (IsFolderHit(hit)) {
        if (inNewTab) OpenTab(side, hit.path, false);
        else tabs_->Navigate(id, hit.path);
        return;
    }
    OpenWithShell(hit.path);
}

bool MainWindow::OnPaneSearchKey(PaneSide side, UINT vk, bool ctrl, bool shift, bool fromBox) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return false;
    const TabId id = tab->id;
    PaneSearchState* st = ActivePaneSearch(*tab);
    if (fromBox) {
        switch (vk) {
        case VK_ESCAPE: {
            auto it = paneSearches_.find(id);
            if (it != paneSearches_.end() && !it->second.text.empty()) {
                searchEdit_.SetText(L"");
                OnPaneSearchText(id, L"");
            } else {
                searchEdit_.Hide();
            }
            return true;
        }
        case VK_TAB:
            searchEdit_.Hide();   // về danh sách (kết quả)
            if (st && st->selected < 0) SelectSearchRow(side, 0);
            return true;
        case VK_F5:
            if (st) StartPaneSearch(id);
            return true;
        default:
            break;
        }
    }
    if (!st) return false;
    const long count = static_cast<long>(st->search->Order().size());
    ComputeLayout();
    const long page = std::max<long>(1, static_cast<long>(layout_[static_cast<int>(side)].searchVisible) - 1);
    switch (vk) {
    case VK_DOWN: SelectSearchRow(side, st->selected + 1); return true;
    case VK_UP: SelectSearchRow(side, st->selected - 1); return true;
    case VK_NEXT: SelectSearchRow(side, std::max(0L, st->selected) + page); return true;
    case VK_PRIOR: SelectSearchRow(side, st->selected - page); return true;
    case VK_RETURN:
        if (st->selected < 0 && count > 0) SelectSearchRow(side, 0);
        if (fromBox && !ctrl) searchEdit_.Hide();
        OpenSearchResult(side, ctrl);
        return true;
    default: break;
    }
    if (fromBox) return false;   // phím khác: để EDIT xử lý (Home / End / ← → di chuyển con trỏ...)

    // Danh sách kết quả đang có focus (cửa sổ chính).
    switch (vk) {
    case VK_HOME: SelectSearchRow(side, 0); return true;
    case VK_END: SelectSearchRow(side, count - 1); return true;
    case VK_ESCAPE: ClearPaneSearch(id); return true;
    case VK_F5:
        if (shift && !ctrl) return false;   // Shift+F5: copy sang panel kia (CommandPaths)
        StartPaneSearch(id);
        return true;
    case VK_F2: return true;   // đổi tên: chưa hỗ trợ trong kết quả
    case VK_F3: {   // cửa sổ Tìm kiếm đầy đủ, điền sẵn chữ đang tìm
        const std::wstring q = st->text;
        ShowSearch(&q);
        return true;
    }
    case VK_F7:   // thư mục mới: quay về danh sách thư mục trước
        ClearPaneSearch(id);
        return false;
    case 'A':
        return ctrl;   // Ctrl+A: kết quả chỉ chọn một mục
    case 'N':
        if (ctrl && shift) ClearPaneSearch(id);
        return false;
    case VK_LEFT:
    case VK_RIGHT:   // như chế độ Chi tiết: chuyển panel (không di chuyển con trỏ của danh sách bị che)
        if (dualPane_) ActivatePane(vk == VK_LEFT ? PaneSide::Left : PaneSide::Right);
        return true;
    default: return false;
    }
}

bool MainWindow::OnSearchLButtonDown(const Hit& hit, float x, float y) {
    switch (hit.kind) {
    case HitKind::SearchBox:
        BeginPaneSearch(hit.pane);
        return true;
    case HitKind::SearchClear:
        ActivatePane(hit.pane);
        if (const TabState* tab = ActiveTab(hit.pane)) ClearPaneSearch(tab->id);
        return true;
    case HitKind::SearchType:
        ActivatePane(hit.pane);
        ShowSearchTypeMenu(hit.pane);
        return true;
    case HitKind::SearchDepth:
        ActivatePane(hit.pane);
        ShowSearchDepthMenu(hit.pane);
        return true;
    case HitKind::SearchItem: {
        ActivatePane(hit.pane);
        SelectSearchRow(hit.pane, static_cast<long>(hit.index));
        if (const TabState* tab = ActiveTab(hit.pane))
            if (auto p = SearchSelectedPath(*tab)) searchDrag_ = SearchDragCandidate{*p, x, y};
        return true;
    }
    case HitKind::SearchEmpty:
        ActivatePane(hit.pane);
        return true;
    default:
        return false;
    }
}

bool MainWindow::OnSearchDoubleClick(const Hit& hit) {
    if (hit.kind != HitKind::SearchItem) return hit.kind == HitKind::SearchEmpty || hit.kind == HitKind::SearchBox;
    searchDrag_.reset();
    SelectSearchRow(hit.pane, static_cast<long>(hit.index));
    OpenSearchResult(hit.pane, false);
    return true;
}

bool MainWindow::OnSearchMouseMove(float x, float y) {
    if (!searchDrag_) return false;
    if (!KeyDown(VK_LBUTTON)) {
        searchDrag_.reset();
        return false;
    }
    const float dx = static_cast<float>(GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) / Scale();
    const float dy = static_cast<float>(GetSystemMetricsForDpi(SM_CYDRAG, dpi_)) / Scale();
    if (std::fabs(x - searchDrag_->x) <= dx && std::fabs(y - searchDrag_->y) <= dy) return true;
    const Path path = searchDrag_->path;
    searchDrag_.reset();
    edit_.Cancel();
    SetHover(Hit{});
    DWORD effect = DROPEFFECT_NONE;
    StartFileDrag(hwnd_, {path}, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
    dropHover_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

bool MainWindow::OnSearchRButtonUp(const Hit& hit, POINT screen) {
    switch (hit.kind) {
    case HitKind::SearchItem:
        ActivatePane(hit.pane);
        SelectSearchRow(hit.pane, static_cast<long>(hit.index));
        ShowSearchItemMenu(hit.pane, screen);
        return true;
    case HitKind::SearchEmpty:
    case HitKind::SearchType:
    case HitKind::SearchDepth:
    case HitKind::SearchBox:
    case HitKind::SearchClear:
        return true;
    default:
        return false;
    }
}

bool MainWindow::OnSearchMouseWheel(PaneSide side, int delta) {
    const TabState* tab = ActiveTab(side);
    PaneSearchState* st = tab ? ActivePaneSearch(*tab) : nullptr;
    if (!st) return false;
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const long step = lines == WHEEL_PAGESCROLL ? static_cast<long>(L.searchVisible) : static_cast<long>(lines);
    const long count = static_cast<long>(st->search->Order().size());
    const long maxTop = std::max(0L, count - static_cast<long>(L.searchVisible));
    st->top = static_cast<size_t>(std::clamp(static_cast<long>(st->top) - delta * step / WHEEL_DELTA, 0L, maxTop));
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

// ---------------------------------------------------------------------------
// Menu
// ---------------------------------------------------------------------------

void MainWindow::ShowSearchTypeMenu(PaneSide side) {
    const TabState* tab = ActiveTab(side);
    PaneSearchState* st = tab ? ActivePaneSearch(*tab) : nullptr;
    if (!st) return;
    const PaneLayout& L = layout_[static_cast<int>(side)];
    PaneSearch& s = *st->search;
    const auto exts = s.Extensions();
    enum : UINT { kAll = 1, kFolders = 2, kExtFirst = 100 };
    HMENU menu = CreatePopupMenu();
    auto add = [&](UINT id, const std::wstring& text, bool checked) {
        MENUITEMINFOW mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING;
        mi.fType = MFT_RADIOCHECK;
        mi.fState = checked ? MFS_CHECKED : 0;
        mi.wID = id;
        std::wstring label = MenuText(text);
        mi.dwTypeData = label.data();
        InsertMenuItemW(menu, GetMenuItemCount(menu), TRUE, &mi);
    };
    const SearchTypeFilter& f = s.TypeFilter();
    add(kAll, L"All types\t" + std::to_wstring(s.Hits().size()), f.kind == SearchTypeFilter::Kind::All);
    add(kFolders, L"Folders\t" + std::to_wstring(s.FolderCount()), f.kind == SearchTypeFilter::Kind::Folders);
    bool currentListed = f.kind != SearchTypeFilter::Kind::Extension;
    if (!exts.empty()) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < exts.size() && i < kTypeMenuMax; ++i) {
        const bool on = f.kind == SearchTypeFilter::Kind::Extension && f.extension == exts[i].extension;
        currentListed = currentListed || on;
        add(kExtFirst + static_cast<UINT>(i), ExtensionLabel(exts[i].extension) + L"\t" + std::to_wstring(exts[i].count), on);
    }
    if (!currentListed) add(kExtFirst + static_cast<UINT>(kTypeMenuMax), ExtensionLabel(f.extension) + L"\t0", true);
    const POINT pt = ToScreen(L.searchType.left, L.searchType.bottom + 2);
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd == 0) return;
    if (cmd == kAll) s.SetTypeFilter(SearchTypeFilter::All());
    else if (cmd == kFolders) s.SetTypeFilter(SearchTypeFilter::Folders());
    else if (cmd >= kExtFirst && cmd - kExtFirst < exts.size() && cmd - kExtFirst < kTypeMenuMax)
        s.SetTypeFilter(SearchTypeFilter::Extension(exts[cmd - kExtFirst].extension));
    else return;
    st->selected = -1;
    st->top = 0;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ShowSearchDepthMenu(PaneSide side) {
    const PaneLayout& L = layout_[static_cast<int>(side)];
    HMENU menu = CreatePopupMenu();
    UINT id = 1;
    for (int d : kDepthChoices) {
        MENUITEMINFOW mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING;
        mi.fType = MFT_RADIOCHECK;
        mi.fState = d == searchDepth_ ? MFS_CHECKED : 0;
        mi.wID = id++;
        std::wstring label = DepthLabel(d);
        if (d == PaneSearch::kDefaultDepth) label += L" (default)";
        mi.dwTypeData = label.data();
        InsertMenuItemW(menu, GetMenuItemCount(menu), TRUE, &mi);
    }
    const bool custom = std::find(std::begin(kDepthChoices), std::end(kDepthChoices), searchDepth_) == std::end(kDepthChoices);
    if (custom) {   // giá trị khác do sửa tay settings.txt
        std::wstring label = DepthLabel(searchDepth_);
        AppendMenuW(menu, MF_STRING | MF_CHECKED | MF_GRAYED, 0, label.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"Links (shortcuts, junctions) are never followed");
    const POINT pt = ToScreen(L.searchDepth.left, L.searchDepth.bottom + 2);
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd < 1 || cmd > std::size(kDepthChoices)) return;
    const int depth = kDepthChoices[cmd - 1];
    if (depth == searchDepth_) return;
    searchDepth_ = depth;
    EditShared([depth](SharedSettings& s) { s.searchDepth = depth; });   // nhớ cho lần sau, mọi cửa sổ
    RestartPaneSearches();
}

void MainWindow::ShowSearchItemMenu(PaneSide side, POINT screen) {
    const TabState* tab = ActiveTab(side);
    const PaneSearchState* st = tab ? ActivePaneSearch(*tab) : nullptr;
    if (!st || st->selected < 0 || static_cast<size_t>(st->selected) >= st->search->Order().size()) return;
    const SearchHit hit = st->search->Hits()[st->search->Order()[static_cast<size_t>(st->selected)]];
    const bool folder = IsFolderHit(hit);
    if (useCompactMenu_ && !KeyDown(VK_SHIFT)) {
        MenuSubject s;
        s.paths = {hit.path};
        s.singleDir = folder;
        s.allFiles = !folder;
        s.searchResult = true;
        if (!ShowCompactMenu(s, screen)) return;   // false: đã chọn lệnh hoặc đóng menu
    }
    // Menu Explorer đầy đủ ("Show more options", Shift, hoặc Cài đặt chọn menu cổ điển).
    enum : UINT { kLocation = kAppMenuFirst, kNewTab };
    std::vector<AppMenuItem> top;
    if (hit.path.Parent()) top.push_back({kLocation, L"Open file location"});
    if (folder && MenuOn(kMenuNewTab)) top.push_back({kNewTab, L"Open in new tab"});
    const UINT cmd = ShowShellContextMenu(hwnd_, {hit.path}, screen, KeyDown(VK_SHIFT), [&](const std::wstring& verb) {
        if (_wcsicmp(verb.c_str(), L"rename") == 0) return true;   // chưa đổi tên được trong kết quả
        if (folder && (_wcsicmp(verb.c_str(), L"open") == 0 || _wcsicmp(verb.c_str(), L"ExplorerPlus") == 0)) {
            OpenSearchResult(side, false);
            return true;
        }
        return false;
    }, top);
    switch (cmd) {
    case kLocation: OpenSearchResult(side, true); break;
    case kNewTab: OpenSearchResult(side, false, true); break;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}
