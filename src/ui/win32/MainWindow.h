#pragma once
// Cửa sổ chính. Xem docs/ARCHITECTURE.md §11.1.
//
//   ┌──────────────────────── thanh tiêu đề tự vẽ ─────────────────────────────────┐
//   │ [icon] [tab][tab][+]              (kéo cửa sổ)  [💾] [◫]  [–][□][✕]          │
//   ├──────────────────────────────────────────────────────────────────────────────┤
//   │ toolbar (chỉ icon): [Mới] | [✂][⧉][📋][✎][🗑] | [Xem ▾][Đuôi][Ẩn][Xem trước] │
//   ├──────────┬─────────────────────────────┬──────────────────────┬┬─────────────┤
//   │ Sidebar  │ [←][→][↑] [ C: › a › b › ][⟳]│ (panel thứ hai —     ││ Xem trước   │
//   │ ▾ Truy   │ Tên | Kích thước | Ngày sửa │  tuỳ chọn)           ││ (tuỳ chọn,  │
//   │ ▾ Đã ghim│ danh sách / lưới biểu tượng │                      ││  kéo vạch   │
//   │ › Gần đây│                             │                      ││  để đổi     │
//   │ ▾ Máy t. │ trạng thái                  │                      ││  độ rộng)   │
//   ├──────────┴─────────────────────────────┴──────────────────────┴┴─────────────┤
//   │ thanh tiến độ job (khi có)                                                   │
//   └──────────────────────────────────────────────────────────────────────────────┘
//
//   MainWindow.cpp          — vòng đời, window proc (kể cả khung cửa sổ tự vẽ), tra cứu chung
//   MainWindowInput.cpp     — chuột, bàn phím, chọn mục, cuộn
//   MainWindowCommands.cpp  — lệnh, cây This PC, clipboard, hộp thoại
//   MainWindowTabs.cpp      — kéo tab, menu tab, mở / đóng tab
//   MainWindowDragDrop.cpp  — kéo-thả file (OLE)
//   MainWindowMenus.cpp     — menu chuột phải, menu xem / lịch sử / cột
//   MainWindowPreview.cpp   — panel xem trước
//   MainWindowSearch.cpp    — ô tìm kiếm của panel (cạnh nút Làm mới) và danh sách kết quả
//   MainWindowSettings.cpp  — folders.txt, settings.txt, Gần đây, workspaces, jump list
//   MainWindowPaint.cpp     — bố cục, vẽ, hit-test
//   MainWindowInternal.h    — hằng số, hàm tiện ích dùng chung giữa các file trên
//   (bảng đầy đủ: docs/ARCHITECTURE.md §11.1)

#include <windows.h>

#include <d2d1.h>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "AppController.h"
#include "BackgroundRunner.h"
#include "CompactMenu.h"
#include "D2DRenderer.h"
#include "IconCache.h"
#include "InlineEdit.h"
#include "MediaPreview.h"
#include "JobQueue.h"
#include "PaneSearch.h"
#include "ProgressDialog.h"
#include "QuickSearch.h"
#include "RecentFilter.h"
#include "SearchEdit.h"
#include "SearchWindow.h"
#include "Session.h"
#include "Settings.h"
#include "SettingsDialog.h"
#include "ShellFileOperation.h"
#include "ShellIntegration.h"
#include "ShellWindowRegistration.h"
#include "TabManager.h"
#include "Theme.h"
#include "VirtualFS.h"
#include "Win32AppHost.h"
#include "Workspaces.h"
#include "win32/Win32Environment.h"
#include "win32/Win32FileSystem.h"
#include "win32/Win32IconProvider.h"
#include "win32/Win32LaneLock.h"
#include "win32/Win32Watcher.h"

class DropTarget;   // DragDrop.h
struct TabDragInfo; // DragDrop.h

enum class ViewMode : int { Details = 0, List = 1, SmallIcons = 2, LargeIcons = 3 };

// Cột ở chế độ Chi tiết (id cố định; thứ tự hiển thị nằm trong MainWindow::columns_).
enum Column : int { kColName = 0, kColType, kColSize, kColModified, kColumnCount };

enum class ToolCommand : size_t { NewFolder, Cut, Copy, Paste, Rename, Delete, View, Extensions, Hidden, Preview, Settings, Search };

enum class HitKind {
    None,
    Caption,       // vùng trống của thanh tiêu đề (kéo cửa sổ)
    AppIcon,       // icon ứng dụng (menu hệ thống)
    CaptionMin,
    CaptionMax,
    CaptionClose,
    DualToggle,
    WorkspaceSave, // nút "lưu tab vào workspace" trên thanh tab
    Toolbar,       // index = ToolCommand
    Sidebar,       // index = mục trong sidebar
    SidebarRemove, // index = mục "Gần đây": nút × (ẩn khỏi danh sách)
    SidebarExpand, // index = nút ›/⌄ của một nút trong cây This PC
    SidebarSection,// index = mục lớn (SidebarSection)
    Pane,          // vùng trống trong panel
    Tab,
    TabClose,
    NewTab,
    TabList,       // nút "▾ N" cuối thanh tab: danh sách mọi tab của panel
    TabScroll,     // nút ‹ (index 0) / › (index 1) ở hai đầu thanh tab khi thiếu chỗ
    PreviewText,   // vùng văn bản trong panel xem trước (chọn / copy)
    NavBack,
    NavForward,
    NavUp,
    NavRefresh,
    PathBar,       // vùng trống của ô địa chỉ (bấm để sửa)
    Crumb,         // index = vị trí trong PaneLayout::crumbs
    CrumbChevron,  // index = vị trí trong PaneLayout::crumbs
    CrumbOverflow,
    Header,        // index = id cột (Column)
    HeaderDivider, // index = cột có mép phải đang được kéo
    Item,          // index = vị trí trong view.order
    ListEmpty,
    ScrollBar,
    BannerParent,
    BannerClose,
    Preview,
    PreviewSplitter,
    PreviewPlay,      // nút Play dưới ảnh xem trước (video, GIF, WebP) hoặc chính ảnh đó: bắt đầu phát
    PreviewPlayPause, // nút phát / tạm dừng, hoặc bấm vào khung hình đang phát
    PreviewSeek,      // thanh thời gian của video (bấm / kéo để tua)
    PreviewMute,
    SearchBox,     // ô tìm kiếm trên hàng điều hướng (bấm để gõ)
    SearchClear,   // nút × trong ô tìm kiếm
    SearchType,    // nút lọc theo loại (Tất cả / Thư mục / đuôi file) phía trên kết quả
    SearchDepth,   // nút số cấp thư mục con
    SearchItem,    // index = vị trí trong PaneSearch::Order()
    SearchEmpty,   // vùng trống của danh sách kết quả
    JobPause,      // id = JobId
    JobCancel,
};

struct Hit {
    HitKind  kind = HitKind::None;
    PaneSide pane = PaneSide::Left;
    size_t   index = 0;
    uint64_t id = 0;

    bool operator==(const Hit&) const = default;
};

class MainWindow {
public:
    static constexpr const wchar_t* kClassName = L"ExplorerPlus.MainWindow";

    MainWindow();
    ~MainWindow();

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    // freshWindow: cửa sổ mới tách ra từ một tab (không khôi phục tab của phiên); placeAt: vị trí, kích thước.
    // workspace: mở các tab của workspace này thay cho tab của phiên (--workspace=<id>: sidebar, jump list).
    bool Create(int showCmd, std::vector<Path> openPaths, bool freshWindow = false,
                std::optional<RECT> placeAt = std::nullopt, std::optional<uint64_t> workspace = std::nullopt);

private:
    // Bố cục một panel. Danh sách được chia thành "dòng" (line):
    //   - row-major (Chi tiết, Biểu tượng nhỏ/lớn): một dòng = một hàng ngang gồm perLine mục, cuộn dọc;
    //   - column-major (Danh sách): một dòng = một cột dọc gồm perLine mục, cuộn ngang.
    // TabState::scrollTopRow lưu dòng đầu tiên đang hiển thị.
    struct PaneLayout {
        struct TabRect {
            TabId       id;
            size_t      index;   // vị trí trong PaneState::tabs (khi thiếu chỗ chỉ một đoạn tab được vẽ)
            D2D1_RECT_F rect;
            D2D1_RECT_F close;
        };
        // Một đoạn của ô địa chỉ: [nhãn][›]. Bấm nhãn → tới thư mục đó; bấm › → menu thư mục con.
        struct Crumb {
            Path         path;
            std::wstring label;
            D2D1_RECT_F  rect{}, chevron{};
        };
        bool visible = false;
        D2D1_RECT_F bounds{}, tabStrip{}, pathRow{}, pathBox{}, banner{}, header{}, list{}, status{};
        std::vector<Crumb> crumbs;         // các đoạn đang hiển thị (từ trái sang)
        std::vector<Crumb> hiddenCrumbs;   // các đoạn đầu bị ẩn vì thiếu chỗ (từ gốc xuống)
        D2D1_RECT_F crumbOverflow{}, pathIcon{};
        D2D1_RECT_F navBack{}, navForward{}, navUp{}, navRefresh{};
        D2D1_RECT_F scrollTrack{}, scrollThumb{};
        D2D1_RECT_F newTab{}, tabList{}, bannerParent{}, bannerClose{};
        D2D1_RECT_F tabScroll[2]{};      // nút ‹ / › (rỗng khi mọi tab đều vẽ được)
        // Chỉ các tab đang vẽ (liên tiếp; gồm tab đang mở, trừ khi người dùng vừa cuộn bằng ‹ ›).
        std::vector<TabRect> tabRects;
        size_t tabCount = 0;             // tổng số tab của panel
        // Nút ‹ (right = false) / › còn dời được đoạn tab (còn tab khuất về phía đó).
        bool CanScrollTabs(bool right) const {
            if (tabRects.empty() || tabScroll[0].right <= tabScroll[0].left) return false;
            return right ? tabRects.back().index + 1 < tabCount : tabRects.front().index > 0;
        }
        // Lưới mục.
        ViewMode mode = ViewMode::Details;
        bool     rowMajor = true;
        float    itemsLeft = 0, itemsRight = 0, itemW = 0, itemH = 24;
        size_t   perLine = 1, visibleLines = 1, lineCount = 0, topLine = 0;
        // Cột (chỉ chế độ Chi tiết): mép trái/phải theo id cột; `cols` = id các cột đang hiện, theo thứ tự.
        float colLeft[kColumnCount]{}, colRight[kColumnCount]{};
        std::vector<int> cols;
        bool drives = false;   // tab đang ở This PC: lưới ô ổ đĩa (icon, tên, thanh dung lượng), không theo viewMode_
        // Ô tìm kiếm (MainWindowSearch.cpp): nằm trên hàng điều hướng, ngay sau nút Làm mới. Khi tab đang có truy vấn
        // (search), vùng danh sách hiện kết quả: dải bộ lọc + header Tên | Thư mục | Kích thước | Ngày sửa + các hàng.
        D2D1_RECT_F searchBox{}, searchClear{};
        bool        search = false;
        D2D1_RECT_F searchBar{}, searchType{}, searchDepth{};
        float       searchCols[5]{};   // mép trái 4 cột kết quả, rồi mép phải cột cuối
        size_t      searchTop = 0, searchVisible = 0;   // hàng đầu đang vẽ, số hàng vừa khung
        bool hasBanner = false, hasScroll = false;
    };
    struct JobLayout {
        JobId       id;
        size_t      snap = 0;   // vị trí trong jobSnapshot_
        D2D1_RECT_F row, text, bar, pause, cancel;
    };
    struct ToolButton {
        ToolCommand  command;
        D2D1_RECT_F  rect;
        const wchar_t* glyph;
        std::wstring label;     // rỗng: chỉ icon (có tooltip)
        std::wstring tooltip;
        bool         toggled = false;
        bool         enabled = true;
    };
    // Các mục lớn của sidebar; bit (1 << section) trong sidebarCollapsed_ = đang thu gọn.
    // Bitmask được lưu trong phiên, nên mục mới luôn thêm vào cuối enum (thứ tự hiển thị do BuildSidebar quyết định).
    enum SidebarSection : int {
        kSectionQuick = 0, kSectionPinned, kSectionRecent, kSectionComputer, kSectionWorkspaces, kSectionCount
    };
    struct SidebarItem {
        // Header: tiêu đề mục lớn. Hint: dòng chữ mờ, không bấm được.
        // ThisPc / Drive / TreeFolder: các nút của cây This PC (mục kSectionComputer).
        // Workspace: một workspace (path rỗng, xem workspaceId).
        // Location: thư mục đồng bộ cloud / điện thoại, ổ mạng chưa nối lại, network location (cây This PC, cùng
        // cấp với ổ đĩa).
        enum class Kind { Header, Place, Pinned, Recent, ThisPc, Drive, TreeFolder, Hint, Workspace, Location };
        Kind         kind;
        int          section;
        std::wstring label;
        Path         path;
        DriveInfo    drive;            // chỉ dùng khi kind == Drive
        LocationInfo location;         // chỉ dùng khi kind == Location
        bool         directory = true; // Recent: false nếu là file
        int          depth = 0;          // cây This PC: 0 = This PC, 1 = ổ đĩa, 2+ = thư mục
        bool         expandable = false; // có (hoặc có thể có) thư mục con → vẽ nút ›
        bool         expanded = false;
        uint64_t     workspaceId = 0;    // chỉ dùng khi kind == Workspace
    };
    struct SidebarRow {
        size_t      item;
        D2D1_RECT_F rect;
    };
    struct PendingConflict {
        ConflictRequest request;
        ConflictReply   reply;
    };
    struct ColumnDrag {
        int   column;
        float startX;
        float startWidth;
    };
    struct PreviewDrag {
        float startX;
        float startWidth;
    };
    // Nhấn chuột trái trên một mục: có thể là bắt đầu kéo-thả.
    struct DragCandidate {
        PaneSide pane;
        size_t   index;
        float    x, y;
        bool     deferSelect;   // mục đã được chọn sẵn: chỉ đổi vùng chọn khi nhả chuột mà không kéo
    };
    // Nhấn chuột trái trên một tab: có thể là bắt đầu kéo tab.
    struct TabDragCandidate {
        TabId    id;
        PaneSide pane;
        float    x, y;
    };
    // Khe sẽ thả tab vào (vạch dọc giữa hai tab).
    struct TabDropMark {
        PaneSide pane;
        size_t   slot;
        bool operator==(const TabDropMark&) const = default;
    };
    // Chọn nhiều mục bằng cách kéo khung từ chỗ trống của danh sách (rubber band / marquee).
    struct Marquee {
        PaneSide              pane;
        D2D1_POINT_2F         start{};   // toạ độ nội dung (không đổi khi cuộn), xem ToContent
        D2D1_POINT_2F         mouse{};   // vị trí chuột hiện tại (client, DIP)
        D2D1_POINT_2F         down{};    // vị trí bấm (client) — ngưỡng bắt đầu kéo
        std::vector<uint32_t> base;      // Ctrl / Shift: vùng chọn có sẵn (tăng dần)
        bool                  toggle = false;   // Ctrl: đảo trạng thái các mục trong khung
        bool                  active = false;   // đã kéo quá ngưỡng
        bool                  ctrl = false, shift = false;
        std::optional<size_t> pressRow;         // bấm vào phần trống của hàng này: nhả mà không kéo = chọn hàng
    };
    // Nơi thả khi kéo-thả.
    struct DropDest {
        Path               dir;
        std::optional<Hit> highlight;
        bool               pin = false;   // thả vào mục "Đã ghim": ghim thư mục thay vì copy/di chuyển
    };
    // Ô tìm kiếm của một tab (MainWindowSearch.cpp). Có mục trong paneSearches_ khi người dùng đã gõ vào ô.
    struct PaneSearchState {
        std::unique_ptr<PaneSearch> search;
        std::wstring                text;           // chữ trong ô
        long                        selected = -1;  // vị trí trong search->Order(); -1 = chưa chọn
        size_t                      top = 0;        // hàng đầu đang hiện
    };
    struct SearchDragCandidate {
        Path  path;
        float x, y;
    };
    struct PreviewText {
        Path         path;
        bool         loading = true;
        bool         binary = false;
        bool         truncated = false;   // chỉ đọc phần đầu file (file lớn)
        uint64_t     fileSize = 0;
        std::wstring text;
    };
    // SVG xem trước bằng Direct2D (khi Shell không có thumbnail cho SVG).
    struct PreviewSvg {
        Path        path;
        bool        loading = true;
        bool        failed = false;
        std::string bytes;
        Microsoft::WRL::ComPtr<ID2D1SvgDocument> doc;
        uint64_t    deviceGeneration = 0;
    };

    static LRESULT CALLBACK StaticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Proc(UINT msg, WPARAM wp, LPARAM lp);

    // --- Vòng đời ---
    void OnCreated();
    bool OnClose();
    void OnDestroy();
    void ApplyTheme();
    void OnDpiChanged(UINT dpi, const RECT* suggested);
    void RecreateEditFont();
    void SaveSessionNow();

    // --- Khung cửa sổ tự vẽ (MainWindow.cpp) ---
    LRESULT OnNcCalcSize(WPARAM wp, LPARAM lp);
    LRESULT OnNcHitTest(LPARAM lp);
    int  ResizeBorderPx() const;

    // --- Vẽ (MainWindowPaint.cpp) ---
    void ComputeLayout();
    void LayoutItems(PaneLayout& L, const TabState* tab);
    void LayoutToolbar();
    void Paint();
    void PaintTitleBar();
    void PaintTabs(PaneSide side);
    void PaintToolbar();
    void PaintSidebar();
    void PaintPane(PaneSide side);
    void PaintItems(PaneSide side, const TabState& tab);
    void PaintItemIcon(const TabState& tab, const FileEntry& e, const D2D1_RECT_F& box, float sizeDip, bool thumbnail,
                       float opacity = 1.0f);
    void PaintPreview();
    void PaintJobs();
    void PaintAppIcon();
    void PaintPathBox(PaneSide side, const TabState& tab);
    void PaintTooltip();
    std::optional<std::pair<D2D1_RECT_F, std::wstring>> TooltipFor(const Hit& hit) const;
    void UpdateTimers();
    void LayoutCrumbs(PaneLayout& L, const TabState* tab);
    float PreviewWidthFor(float windowWidth) const;
    Hit  HitTest(float x, float y) const;
    std::wstring BannerText(const TabState& tab) const;
    bool BannerVisible(const TabState& tab) const;
    std::vector<SidebarItem> BuildSidebar() const;
    D2D1_RECT_F SidebarRemoveRect(const D2D1_RECT_F& row) const;
    D2D1_RECT_F SidebarChevronRect(const SidebarItem& item, const D2D1_RECT_F& row) const;   // nút ›/⌄ của cây
    float SidebarTextLeft(const SidebarItem& item, const D2D1_RECT_F& row) const;            // mép trái tên mục
    std::wstring TypeName(const TabState& tab, const FileEntry& e) const;   // cột Loại: "Text Document"...
    std::wstring ItemLabel(const TabState& tab, const FileEntry& e) const;  // tên hiển thị (ổ đĩa trong This PC)
    const DriveInfo* DriveFor(const Path& root) const;
    void PaintDriveTile(const TabState& tab, const FileEntry& e, const D2D1_RECT_F& r, D2D1_COLOR_F textColor);

    // --- Hình học lưới mục ---
    D2D1_RECT_F ItemRect(PaneSide side, size_t index) const;
    D2D1_RECT_F RowFillRect(const PaneLayout& L, const D2D1_RECT_F& row) const;   // nền chọn/hover (Chi tiết)
    D2D1_RECT_F NameRect(PaneSide side, size_t index) const;
    std::optional<size_t> IndexAt(PaneSide side, float x, float y) const;

    // --- Tiện ích ---
    float Scale() const { return static_cast<float>(dpi_) / 96.0f; }
    uint32_t Px(float dip) const { return static_cast<uint32_t>(dip * Scale() + 0.5f); }
    RECT ToPx(const D2D1_RECT_F& r) const;
    POINT ToScreen(float x, float y) const;
    const TabState* ActiveTab(PaneSide side) const;
    const TabState* ActiveTab() const { return ActiveTab(ActiveSide()); }
    PaneSide ActiveSide() const { return dualPane_ ? tabs_->State().activePane : PaneSide::Left; }
    static PaneSide Other(PaneSide s) { return s == PaneSide::Left ? PaneSide::Right : PaneSide::Left; }
    std::optional<size_t> RowOfEntry(const TabState& tab, uint32_t entry) const;
    std::vector<Path> SelectedPaths(const TabState& tab) const;
    Path EntryPath(const TabState& tab, uint32_t entry) const;
    std::wstring DisplayName(std::string_view name, bool isDirectory) const;   // ẩn đuôi file nếu cần
    // Tên ngắn của thư mục: tên ổ đĩa ("Local Disk (C:)") với thư mục gốc, ngược lại tên thư mục.
    std::wstring FolderLabel(const Path& path) const;

    // --- Chuột / bàn phím ---
    void OnLButtonDown(float x, float y, WPARAM keys);
    void OnLButtonUp();
    void OnLButtonDblClk(float x, float y);
    void OnMouseMove(float x, float y);
    void OnRButtonUp(float x, float y);
    void OnMButtonUp(float x, float y);
    void OnXButtonUp(bool forward, float x, float y);
    void OnMouseWheel(int delta, float x, float y);
    bool OnSetCursor();
    bool OnKeyDown(UINT vk, bool alt);
    void OnChar(wchar_t ch);
    void DragScroll(float x, float y);
    void SetHover(const Hit& hit);

    // --- Kéo-thả (OLE) ---
    void BeginDrag();
    std::optional<DropDest> DropTargetAt(float x, float y);
    // Kéo dữ liệu kiểu file mà app chưa đọc được đường dẫn (file trong WinRAR / 7-Zip, đính kèm mail):
    // chỉ trả về thư mục sẽ nhận, Shell lo phần copy (DragDrop.h). drop = true: đang thả.
    std::optional<Path> ShellDropFolder(POINTL pt, bool drop);
    DWORD ChooseDropEffect(const Path& dir, DWORD keys, DWORD allowed, const std::vector<Path>& paths) const;
    DWORD OnDragOver(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths);
    DWORD OnDrop(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths);
    void  OnDragLeave();
    void  SpringLoad(const Hit& hit);
    // Kéo tab: đổi chỗ, sang panel kia, sang cửa sổ khác (gộp), thả ra ngoài (tách cửa sổ mới).
    void  BeginTabDrag();
    std::optional<TabDropMark> TabDropAt(float x, float y) const;
    DWORD OnTabDragOver(POINTL pt, const TabDragInfo& tab);
    DWORD OnTabDrop(POINTL pt, const TabDragInfo& tab);
    void  MoveTabToNewWindow(TabId id, std::optional<POINT> screenAt);
    void  CloseTransferredTab(TabId id);   // tab đã sang cửa sổ khác: đóng mà không làm mất panel phải
    bool  SpawnWindow(const Path& path, const RECT& rect);
    bool  SpawnProcess(const std::wstring& arguments);   // chạy thêm một instance của app với tham số này
    HBITMAP MakeTabDragImage(const std::wstring& title, SIZE& size) const;
    void  ShowTabMenu(TabId id, PaneSide side, POINT screen);
    void  ShowTabListMenu(PaneSide side);   // nút "▾ N": mọi tab của panel, nút đóng từng tab, đóng tất cả / trừ tab đang mở
    void  ScrollTabs(PaneSide side, bool right);   // nút ‹ / ›: dời đoạn tab đang vẽ một tab
    void  CloseTabsWhere(PaneSide side, const std::function<bool(size_t index, TabId id)>& pred);

    // --- Chọn / cuộn ---
    D2D1_POINT_2F ToContent(const PaneLayout& L, float x, float y) const;   // client → nội dung danh sách
    D2D1_POINT_2F FromContent(const PaneLayout& L, D2D1_POINT_2F c) const;
    void StartMarquee(PaneSide pane, float x, float y, bool ctrl, bool shift, std::optional<size_t> pressRow);
    void UpdateMarquee();   // chọn các mục giao với khung đang kéo
    void EndMarquee();
    bool OnItemLabel(PaneSide side, size_t index, float x);   // điểm bấm trên icon + tên của mục
    void ActivatePane(PaneSide side);
    void SelectRow(PaneSide side, size_t row, bool ctrl, bool shift);
    void SetFocusRow(PaneSide side, size_t row, bool extend);
    void MoveFocus(long delta, bool extend);
    void SelectAll();
    void ClearSelection();
    void ScrollTo(PaneSide side, long topLine);
    void EnsureVisible(PaneSide side, size_t row);

    // --- Lệnh ---
    void OpenRow(PaneSide side, size_t row, bool inNewTab = false);
    void OpenFocused();
    void NavigateActive(const Path& path);
    void CopyOrMoveToOtherPane(bool move);
    void DeleteSelected(bool permanent);
    void Undo();   // Ctrl+Z: hoàn tác di chuyển / đổi tên / xoá vào Thùng rác gần nhất
    void BeginRename();
    void BeginNewFolder();
    void BeginEditPath(PaneSide side);
    void ShowCrumbChildrenMenu(PaneSide side, size_t crumb);
    void ShowCrumbOverflowMenu(PaneSide side);
    void ShowPathMenu(PaneSide side, POINT screen);
    void OpenRecent(const SidebarItem& item);

    void RefreshActive();
    void NewTab(PaneSide side, const Path& path, bool activate);
    // Mở thư mục ở tab: nếu đã có tab (ở panel đang hiện) mở đúng thư mục này thì chuyển sang tab đó
    // (activate = false: giữ nguyên, không làm gì), ngược lại mở tab mới. Dùng cho "mở ở tab mới";
    // "+" / Ctrl+T / Duplicate vẫn luôn tạo tab mới. Trả về id tab.
    TabId OpenTab(PaneSide side, const Path& path, bool activate);
    std::optional<TabId> FindTabByPath(const Path& path, PaneSide prefer) const;
    // Thư mục mở từ ngoài app, do instance mới chuyển sang (WM_COPYDATA, WindowHandoff.h): mỗi thư mục một tab ở
    // panel đang chọn (đã có tab thì chuyển sang tab đó), rồi đưa cửa sổ lên trước.
    void OpenPathsFromOutside(const std::vector<Path>& paths);
    // "Show in folder" của app khác (SHOpenFolderAndSelectItems — ShellWindowRegistration.h): đăng ký thư mục của
    // tab đang mở (gọi mỗi frame, chỉ làm việc khi thư mục đổi), và chọn mục được yêu cầu.
    void SyncShellWindow();
    void OnShellSelectItem(const Path& dir, const std::wstring& name, bool deselectOthers);
    std::wstring TabLabel(const TabState& tab) const;   // tiêu đề tab: ổ đĩa có cả nhãn ("DATA (D:)")
    void CloseActiveTab();
    void CloseTab(TabId id);   // tab cuối của panel trái → đóng app; của panel phải → tắt hai panel
    void ShowSettings(int page = -1);   // page: thẻ mở sẵn (-1: thẻ lần trước)
    void BroadcastSettingsChanged();    // cài đặt dùng chung vừa ghi vào file phiên: báo các instance khác
    void ShowSearch(const std::wstring* name = nullptr);   // cửa sổ Tìm kiếm (F3 / Ctrl+E), gốc = thư mục của tab đang hoạt động
    void ShowQuickSearch();   // Tìm nhanh kiểu Spotlight (Ctrl+F): lọc file / thư mục hay dùng và mục Gần đây
    std::vector<Path> SearchableDriveRoots() const;   // This PC → các ổ sẵn sàng, trừ ổ mạng (tìm kiếm)

    // --- Ô tìm kiếm của panel (MainWindowSearch.cpp) ---
    PaneSearchState*       ActivePaneSearch(const TabState& tab);
    const PaneSearchState* ActivePaneSearch(const TabState& tab) const;   // nullptr: tab không có truy vấn
    const PaneSearchState* ActivePaneSearch(PaneSide side) const;
    std::optional<Path>    SearchSelectedPath(const TabState& tab) const;
    // Mục mà lệnh trên "mục đang chọn" (Copy, Cut, Delete, F5/F6, Copy as path...) áp dụng: kết quả đang chọn khi tab
    // có truy vấn, ngược lại vùng chọn của danh sách.
    std::vector<Path>      CommandPaths(const TabState& tab) const;
    void LayoutSearchBox(PaneLayout& L, float right, float by0, float by1);
    void LayoutPaneSearch(PaneLayout& L, const TabState& tab, float top);
    void PaintSearchBox(PaneSide side, const TabState& tab);
    void PaintSearchResults(PaneSide side, const TabState& tab);
    std::wstring SearchStatusText(const PaneSearchState& s) const;
    void SyncPaneSearches();   // tab đã đóng / đã đi thư mục khác → bỏ truy vấn của nó (gọi mỗi lần tính bố cục)
    void BeginPaneSearch(PaneSide side, std::wstring_view append = {});   // mở ô nhập (append: chữ vừa gõ ở danh sách)
    void OnPaneSearchText(TabId id, const std::wstring& text);
    void StartPaneSearch(TabId id);   // chạy lại với chữ, độ sâu, file ẩn hiện tại
    void RestartPaneSearches();       // đổi độ sâu / file ẩn: tìm lại mọi tab đang có truy vấn
    void ClearPaneSearch(TabId id);
    void ShutdownPaneSearches();      // OnDestroy, trong vùng có canh giờ
    bool OnPaneSearchKey(PaneSide side, UINT vk, bool ctrl, bool shift, bool fromBox);
    bool OnSearchLButtonDown(const Hit& hit, float x, float y);
    bool OnSearchDoubleClick(const Hit& hit);
    bool OnSearchRButtonUp(const Hit& hit, POINT screen);
    bool OnSearchMouseWheel(PaneSide side, int delta);
    bool OnSearchMouseMove(float x, float y);   // kéo một kết quả ra ngoài / sang panel kia
    void SelectSearchRow(PaneSide side, long row);
    void OpenSearchResult(PaneSide side, bool reveal, bool inNewTab = false);
    void ShowSearchTypeMenu(PaneSide side);
    void ShowSearchDepthMenu(PaneSide side);
    void ShowSearchItemMenu(PaneSide side, POINT screen);
    bool DeletePaths(std::vector<Path> sources, bool permanent);   // hỏi (theo Cài đặt) rồi xoá / vào Thùng rác; false: huỷ

    void OpenWithShell(const Path& file);   // mở file bằng ứng dụng mặc định (luồng nền); ghi vào usage.txt
    // Các file đã mở (usage.txt — persist/FileUsage.h): nguồn của danh sách hay dùng trong Tìm nhanh.
    Path UsageFile() const;
    void RecordFileUse(const Path& file);
    void ForgetFileUse(const Path& file);
    void NextTab(int direction);
    void ToggleHidden();
    void ToggleExtensions();
    void TogglePreview();
    void ToggleDualPane();
    void ToggleSidebar();
    void SetViewMode(ViewMode mode);
    void AutoFitColumn(int column);
    void RunTool(ToolCommand command, const D2D1_RECT_F& buttonRect);
    void PinFolder(const Path& path);
    void UnpinFolder(const Path& path);
    void ReloadPlaces();
    void QueryDriveSpace(const Path& root);
    // Ổ mạng đã nhớ / mất kết nối ("Z:/"): nối lại như Explorer (hỏi mật khẩu nếu cần) rồi mở trong panel đang dùng.
    void ReconnectAndOpen(const Path& root);
    // Có tab đang tải: bật kLoadingTimer để chỉ báo đang tải / đang chờ cập nhật theo thời gian.
    void UpdateLoadingTimer();
    bool SlowLoading(const TabState& tab) const;   // đang tải quá kLoadingSlowMs
    void LoadPreviewText(const Path& path);
    void LoadPreviewSvg(const Path& path);
    // Văn bản xem trước: chọn bằng chuột, Ctrl+C / Ctrl+A, cuộn bằng con lăn.
    std::optional<UINT32> PreviewTextPosAt(float x, float y) const;
    void PreviewSelectWordAt(float x, float y);
    void CopyPreviewText(bool all);
    void ShowPreviewTextMenu(POINT screen);
    void ScrollPreviewText(float dy);
    void ResetPreviewTextView();
    void StartPreviewMedia();          // nút Play: phát previewMediaPath_ ngay trong panel xem trước
    void SeekPreviewMedia(float x);    // x trên previewSeek_
    void ClipboardCopy(bool cut);
    void ClipboardPaste();
    // Mục đang nằm trên clipboard dạng "cắt" được vẽ mờ (như File Explorer). Dấu mờ theo clipboard của cả
    // hệ thống: cắt ở Explorer cũng thấy mờ ở đây, và biến mất khi clipboard đổi (WM_CLIPBOARDUPDATE) hoặc Esc.
    void ReadCutMarks();                 // đọc lại clipboard; vẽ lại nếu danh sách đổi
    void ClearCutMarks();                // chỉ bỏ dấu mờ, không đụng tới clipboard
    bool IsCutItem(const TabState& tab, const FileEntry& e) const;
    // Menu chuột phải: kiểu gọn (Windows 11) hoặc menu Explorer đầy đủ, theo Cài đặt; giữ Shift → menu đầy đủ.
    struct MenuSubject {
        std::vector<Path> paths;
        bool singleDir = false;   // đúng một thư mục hoặc ổ đĩa
        bool allFiles = false;    // toàn file (không có thư mục)
        bool drive = false;       // ổ đĩa (trong This PC hoặc sidebar)
        bool thisPc = false;      // chính This PC (sidebar)
        bool recent = false;      // mục "Gần đây" (sidebar)
        bool searchResult = false;   // kết quả của ô tìm kiếm (không thuộc danh sách đang hiện)
        std::optional<size_t> sidebarIndex;   // nullopt: mục trong danh sách của panel đang hoạt động
    };
    bool ShowCompactMenu(const MenuSubject& subject, POINT screen);   // true: người dùng chọn "Show more options"
    bool MenuOn(uint32_t item) const { return (contextMenuItems_ & item) != 0; }   // kMenu*: Cài đặt → Menu
    void ShowItemMenu(POINT screen);
    void ShowClassicItemMenu(POINT screen);
    void ShowBackgroundMenu(POINT screen);
    bool ShowCompactBackgroundMenu(POINT screen);   // true: người dùng chọn "Show more options"
    void ShowClassicBackgroundMenu(POINT screen);
    void ShowSidebarMenu(size_t item, POINT screen);
    void ShowClassicSidebarMenu(size_t item, POINT screen);

    // --- Workspaces (Workspaces.h) ---
    void ReloadWorkspaces();   // đọc lại workspaces.txt (cửa sổ khác vừa đổi)
    void StoreWorkspaces();    // ghi workspaces.txt, báo các cửa sổ khác, cập nhật jump list
    std::vector<SessionTab> TabsForWorkspace(bool& truncated) const;   // tab đang mở, tối đa workspaceMaxTabs_
    void OpenWorkspace(uint64_t id, bool newWindow);
    void ShowWorkspaceSaveMenu();   // nút trên thanh tab: lưu thành workspace mới / cập nhật workspace có sẵn
    void SaveNewWorkspace();
    void UpdateWorkspace(uint64_t id);
    void ShowWorkspaceMenu(uint64_t id, POINT screen);   // chuột phải một workspace ở sidebar
    std::wstring WorkspaceSummary(const Workspace& w) const;   // "3 tabs: A, B, C"

    // --- Jump list của taskbar (JumpList.h) ---
    void UpdateJumpListNow();   // dựng lại nếu nội dung đổi
    bool IsJumpShortcut(const Path& path) const;
    void ToggleJumpShortcut(const Path& path);   // thêm vào / bỏ khỏi danh sách riêng (My shortcuts)
    void OpenInTerminal(const Path& dir);
    // Giải nén file nén bằng Shell (ShellFileOperations::StartExtract).
    // subfolder: thư mục con theo tên file nén; false: ngay thư mục đang chứa nó.
    void ExtractArchiveTo(const Path& archive, bool subfolder);
    std::wstring ExtractToLabel(const Path& archive) const;   // Extract to "photos\"
    AppMenuItem  ArchiveMenuItem(UINT toFolderId, UINT hereId, const Path& archive) const;
    // Ổ USB (DriveInfo::usb): Eject / Format từ menu gọn. Cả hai đưa các tab đang ở trong ổ về This PC trước,
    // để handle theo dõi thư mục của app không giữ ổ lại.
    void LeaveDrive(const Path& root);
    void EjectDrive(const Path& root);
    void FormatDrive(const Path& root);
    void ShowHistoryMenu(PaneSide side, bool back, POINT screen);
    void ShowViewMenu(POINT screen);
    void ShowHeaderMenu(PaneSide side, std::optional<int> column, POINT screen);
    void SetColumnVisible(int column, bool visible);
    void GoUp(const TabState& tab);
    void BeginRenameSidebar(size_t item);
    void RenameViaShell(const Path& item, const std::wstring& oldName, const RECT& px);
    void HideRecent(const Path& path);
    // Cây This PC ở sidebar: mở/đóng nút, nạp thư mục con trên luồng nền (một lần, rồi làm mới khi F5).
    void ToggleSidebarNode(size_t item);
    void LoadTreeChildren(const Path& dir);
    void RefreshTree();
    static Utf8 TreeKey(const Path& p);
    void ApplyRecentFilter();
    RecentRules RecentFilterRules() const;   // quy tắc lọc Gần đây theo Cài đặt (sidebar, Tìm nhanh)
    // Thiết lập theo từng thư mục (folders.txt — persist/FolderPrefs.h): hiện là kiểu sắp xếp.
    Path FolderPrefsFile() const;
    PathKeyFn FolderKeyFn() const;
    SortSpec SortForFolder(const Path& dir);          // TabManagerOptions::sortForFolder
    void StoreFolderSort(const Path& dir, const SortSpec& sort);   // người dùng đổi sort → ghi file, báo cửa sổ khác
    void FlushFolderPrefs();                          // ghi số lần mở đang giữ trong bộ nhớ (lúc đóng cửa sổ)
    void ReloadFolderPrefs();                         // cửa sổ khác vừa ghi folders.txt
    std::vector<Utf8> KeptFolderKeys() const;         // Quick access + đã ghim: không bị loại khỏi cache
    // Cài đặt dùng chung (settings.txt — Settings.h).
    Path SharedSettingsFile() const;
    void LoadSharedFields(const SharedSettings& s);         // chỉ gán biến thành viên
    void StoreSettingsFields(SharedSettings& s) const;      // các trường do hộp thoại Cài đặt sửa
    SharedSettings CurrentShared() const;
    void ApplyShared(const SharedSettings& s);              // gán + lọc Gần đây + jump list + vẽ lại
    void EditShared(const std::function<void(SharedSettings&)>& edit);
    void ReloadSharedSettings();
    bool IsThisPcTab(const TabState& tab) const;
    void SubmitJob(JobType type, std::vector<Path> sources, Path target);
    void ExpectSelection(TabId tab, Utf8 name, Path dir = {});
    void ApplyPendingSelections();

    // --- Hộp thoại ---
    void OnConflict(const ConflictRequest& request, ConflictReply reply);
    void ProcessConflicts();
    bool Confirm(const std::wstring& title, const std::wstring& text, const std::wstring& okText);
    HWND DialogOwner() const;   // cửa sổ tiến độ khi đang chạy nền (cửa sổ chính bị ẩn), ngược lại cửa sổ chính

    // --- Đóng khi còn thao tác file đang chạy ---
    bool HasActiveOperations() const;
    void EnterBackgroundMode();
    void CheckBackgroundDone();
    void UpdateShutdownBlock();
    void ApplySettings(const SettingsValues& values);
    // Hộp thoại tiến độ: hiện khi có job chạy quá ~0,3 giây, đóng khi hết job.
    void UpdateProgressDialog();
    // "Copying "a.txt" from <nguồn> to <đích>": tên thư mục nguồn / đích là liên kết trong hộp thoại tiến độ.
    JobTitleParts JobTitle(JobType type, const std::vector<Path>& sources, const Path& target) const;
    void ShowError(const std::wstring& title, const std::wstring& text);

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    int  showCmd_ = SW_SHOWDEFAULT;
    std::vector<Path> initialPaths_;
    Session session_;

    // Dịch vụ. Thứ tự khai báo = thứ tự khởi tạo; các unique_ptr được giải phóng sớm trong OnDestroy.
    Win32FileSystem   fs_;
    Win32Watcher      watcher_;
    Win32IconProvider iconProvider_;
    Win32Environment  env_;
    Win32AppHost      host_;
    Win32LaneLock     laneLock_;   // lane của JobQueue dùng chung giữa các cửa sổ (QĐ-5); sống lâu hơn jobs_
    // Core của cửa sổ (VirtualFS, TabManager, JobQueue, lệnh thao tác file). tabs_ / jobs_ trỏ vào bên trong app_
    // (lối tắt cho mã sẵn có); nullptr trước OnCreated và sau OnDestroy.
    std::unique_ptr<AppController>    app_;
    TabManager*                       tabs_ = nullptr;
    JobQueue*                         jobs_ = nullptr;
    std::unique_ptr<IconCache>        icons_;
    std::unique_ptr<BackgroundRunner> runner_;
    std::unique_ptr<ShellFileOperations> shellOps_;   // chế độ hộp thoại Windows
    ShellWindowRegistration shellWindow_;              // cửa sổ trong IShellWindows ("Show in folder" chọn được file)
    Path                    shellWantPath_;            // thư mục đã gửi đi dựng PIDL để đăng ký (SyncShellWindow)
    Path                    shellSelectDir_;           // lần "Show in folder" gần nhất: thư mục + các tên đã nhận
    std::vector<Utf8>       shellSelectNames_;

    D2DRenderer renderer_;
    Theme       theme_ = MakeTheme(false);
    InlineEdit  edit_;
    HFONT       editFont_ = nullptr;

    // Bố cục (tính lại mỗi frame và trước mỗi lần hit-test).
    D2D1_RECT_F titleBar_{}, captionMin_{}, captionMax_{}, captionClose_{}, dualToggle_{}, appIcon_{};
    D2D1_RECT_F workspaceButton_{};   // rỗng khi tắt Workspaces
    D2D1_RECT_F commandBar_{}, sidebarArea_{}, previewArea_{};
    std::vector<ToolButton>  tools_;
    std::vector<float>       toolSeparators_;   // x của vạch ngăn nhóm nút
    PaneLayout               layout_[2];
    std::vector<SidebarItem> sidebarItems_;
    std::vector<SidebarRow>  sidebarRows_;
    std::vector<JobProgress> jobSnapshot_;
    std::vector<JobLayout>   jobLayout_;
    D2D1_RECT_F              jobsArea_{};

    // Trạng thái giao diện (lưu trong phiên).
    bool     dualPane_ = false;
    bool     showSidebar_ = true;
    bool     showHidden_ = false;
    bool     showExtensions_ = true;
    bool     showPreview_ = false;
    bool     confirmTrash_ = true;   // hỏi trước khi chuyển vào Thùng rác (Cài đặt)
    bool     windowsFileDialogs_ = false;   // copy/move/xoá bằng IFileOperation (Cài đặt)
    bool     useCompactMenu_ = true;        // menu chuột phải kiểu Windows 11 (Cài đặt)
    uint32_t contextMenuItems_ = 0xFFFFFFFFu;   // mục hiện trong menu gọn: bitmask kMenu* (Cài đặt)
    CompactMenu contextMenu_;
    ViewMode viewMode_ = ViewMode::Details;
    float    colWidth_[kColumnCount] = {360, 140, 96, 150};   // theo id cột (DIP)
    std::vector<int> columns_ = {kColName, kColModified, kColType, kColSize};   // cột đang hiện, theo thứ tự
    float    previewWidth_ = 300;             // DIP; bị kẹp theo cỡ cửa sổ khi tính bố cục
    uint32_t sidebarCollapsed_ = 1u << kSectionRecent;
    std::vector<Path>       pinned_;
    // Workspaces (danh sách dùng chung ở workspaces.txt) và jump list của taskbar.
    WorkspaceStore          workspaces_;
    bool                    workspacesEnabled_ = true;
    int                     workspaceMaxTabs_ = 20;
    std::optional<uint64_t> currentWorkspace_;   // vừa mở / lưu trong cửa sổ này (mục mặc định của nút lưu)
    std::optional<uint64_t> startWorkspace_;     // --workspace=<id>
    uint32_t                jumpListSources_ = kJumpDefault;
    std::vector<Path>       jumpShortcuts_;
    std::wstring            jumpSignature_;      // nội dung jump list đã dựng lần trước

    // Thiết lập theo thư mục (folders.txt). `folderOpens_` là số lần mở chưa ghi ra file (gộp lại, ghi khi
    // đóng cửa sổ hoặc khi có thay đổi khác) — không ghi đĩa mỗi lần điều hướng.
    FolderPrefs                                        folderPrefs_;
    std::map<Utf8, std::pair<Path, uint32_t>>          folderOpens_;

    std::vector<KnownPlace> places_;
    std::vector<KnownPlace> recentAll_;   // danh sách của Windows (chưa lọc)
    std::vector<KnownPlace> recent_;      // sau khi lọc theo Cài đặt và mục bị ẩn
    std::vector<Path>       recentHidden_;
    std::vector<Utf8>       recentIgnorePaths_;
    Utf8                    recentIgnoreTypes_;
    int                     recentShow_ = kRecentShowAll;
    int                     recentCount_ = kRecentCountDefault;
    std::map<Utf8, Path>              treeExpanded_;   // TreeKey → nút đang mở (ổ đĩa, thư mục)
    std::map<Utf8, std::vector<Path>> treeChildren_;   // TreeKey → thư mục con đã nạp
    std::map<Utf8, bool>              treeLoading_;    // TreeKey đang được nạp
    mutable std::map<std::wstring, std::wstring> typeNames_;   // đuôi file → tên loại của Shell
    std::vector<DriveInfo>  drives_;
    std::vector<LocationInfo> locations_;      // thư mục đồng bộ cloud / điện thoại, ổ mạng chưa nối lại (cây This PC)
    std::set<Utf8>          driveSpaceInFlight_;   // PathKey của ổ mạng đang được hỏi dung lượng
    std::set<wchar_t>       reconnecting_;         // ổ mạng đang nối lại (chặn bấm lặp)
    bool                    loadingTimer_ = false;   // kLoadingTimer đang chạy
    std::optional<PreviewText> previewText_;
    std::optional<PreviewSvg>  previewSvg_;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> previewLayout_;   // layout của previewText_->text
    float         previewLayoutW_ = 0;
    float         previewScroll_ = 0, previewMaxScroll_ = 0;
    UINT32        previewSelAnchor_ = 0, previewSelCaret_ = 0;   // vị trí ký tự; bằng nhau = không chọn
    bool          previewSelecting_ = false;   // đang kéo chuột chọn chữ
    bool          previewFocus_ = false;       // lần bấm cuối ở văn bản xem trước: Ctrl+C / Ctrl+A đi tới đây
    D2D1_RECT_F   previewTextRect_{};          // vùng văn bản đang vẽ (rỗng: không có văn bản)
    D2D1_POINT_2F previewTextOrigin_{};
    // Phát video / ảnh động trong panel xem trước (MediaPreview.h). Các vùng bấm do PaintPreview đặt mỗi frame.
    std::unique_ptr<MediaPreview> media_;
    Path               previewMediaPath_;   // mục đang xem trước có thể phát (rỗng: không)
    MediaPreview::Kind previewMediaKind_ = MediaPreview::Kind::None;
    D2D1_RECT_F        previewPlay_{}, previewPlayPause_{}, previewSeek_{}, previewMute_{}, previewMediaBox_{};
    D2D1_RECT_F        previewPlayThumb_{};   // ảnh tĩnh của media chưa phát: bấm vào cũng là Play
    bool               mediaSeeking_ = false;   // đang kéo thanh thời gian
    bool  windowActive_ = true;
    float sidebarScroll_ = 0;
    size_t tabFirst_[2] = {0, 0};   // tab đầu tiên đang vẽ trên thanh tab (khi thiếu chỗ)
    // Đã cuộn thanh tab bằng nút ‹ ›: tab đang mở lúc cuộn (được phép nằm ngoài đoạn đang vẽ). Đổi tab đang mở
    // thì bỏ, và đoạn tab lại cuộn tới tab đang mở.
    std::optional<TabId> tabScrollPin_[2];

    Hit  hover_;
    bool trackingMouse_ = false;
    bool trackingNcMouse_ = false;
    WPARAM captionPressed_ = 0;   // HTMINBUTTON / HTMAXBUTTON / HTCLOSE đang được nhấn
    std::optional<PaneSide>   scrollDrag_;
    float                     scrollDragGrab_ = 0;
    std::optional<ColumnDrag> columnDrag_;
    std::optional<PreviewDrag> previewDrag_;
    std::optional<DragCandidate> dragCandidate_;
    std::optional<Marquee>       marquee_;
    std::optional<TabDragCandidate> tabDragCandidate_;
    std::optional<TabDropMark>      tabDropMark_;     // vẽ vạch chèn khi đang kéo tab qua thanh tab
    bool                            tabDropLocal_ = false;   // tab vừa thả vào chính cửa sổ này
    bool                            freshWindow_ = false;
    std::optional<RECT>             placeAt_;
    std::optional<Hit>        dropHover_;      // nơi sẽ thả khi đang kéo-thả (vẽ thay cho hover_)
    // Giữ chuột (khi đang kéo-thả) trên tab / nút + / tiêu đề mục sidebar đang thu gọn một lúc → mở nó ra.
    Hit                       springHit_;
    ULONGLONG                 springStart_ = 0;
    bool                      springFired_ = false;
    std::optional<Hit>        crumbMenuOpen_;  // nút › đang mở menu (vẽ thành ⌄)
    DropTarget*               dropTarget_ = nullptr;
    std::vector<Utf8>         cutKeys_;            // PathKey các mục đang bị cắt (tăng dần); rỗng = không có
    bool                      clipboardListener_ = false;
    std::wstring typeAhead_;
    ULONGLONG    typeAheadTick_ = 0;
    std::map<TabId, uint64_t>      dismissedError_;
    std::deque<PendingConflict>    conflicts_;
    bool conflictDialogOpen_ = false;
    HWND conflictHwnd_ = nullptr;   // hộp thoại trùng tên trong lúc nó mở (progress_ tránh che nó)
    // Người dùng đóng cửa sổ khi còn thao tác đang chạy và chọn chạy tiếp: cửa sổ chính bị ẩn,
    // progress_ chuyển sang chế độ nền; xong hết thì DestroyWindow.
    bool               backgroundMode_ = false;
    ProgressDialog     progress_;
    SearchWindow       search_;
    QuickSearch        quick_;
    std::map<TabId, PaneSearchState>    paneSearches_;
    std::vector<std::unique_ptr<PaneSearch>> retiredSearches_;   // của tab đã đóng, chờ luồng đã huỷ kết thúc
    SearchEdit                          searchEdit_;
    std::optional<TabId>                searchEditTab_;   // tab đang gõ trong ô tìm kiếm
    int                                 searchDepth_ = PaneSearch::kDefaultDepth;   // settings.txt: searchDepth=
    std::optional<SearchDragCandidate>  searchDrag_;
    std::map<JobId, JobTitleParts> jobTitles_;   // "Moving 3 items from A to B"
    std::map<JobId, ULONGLONG>    jobSeen_;     // lúc thấy job chưa xong lần đầu (độ trễ hiện hộp thoại)
    bool               shutdownBlocked_ = false;
    bool jobTimer_ = false;
    bool clearTimer_ = false;
};
