#pragma once
// Trạng thái hai panel, tab, lịch sử điều hướng, selection.
// Xem docs/ARCHITECTURE.md §6.4, §8.
//
// LUỒNG: chỉ dùng trên UI thread (QĐ-2). Không có mutex.
//
// Điều hướng chỉ được "commit" (đổi currentPath, cập nhật lịch sử) khi liệt kê THÀNH CÔNG.
// Nếu thất bại (không có quyền, không tồn tại...), tab ở lại thư mục cũ và đặt lastError.

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "VirtualFS.h"
#include "model/FsError.h"
#include "model/Path.h"
#include "util/CancellationToken.h"

class IAppHost;

using TabId = uint64_t;

enum class PaneSide : uint8_t { Left = 0, Right = 1 };
enum class LoadState : uint8_t { Idle, Loading, Error };
enum class NavKind : uint8_t { Open, Back, Forward, Refresh };

// Chỉ số theo FileEntry trong snapshot hiện tại (không phải theo hàng hiển thị).
// Khi snapshot của CÙNG thư mục thay đổi, được ánh xạ lại theo TÊN.
struct Selection {
    std::vector<uint32_t>   entries;   // tăng dần
    std::optional<uint32_t> anchor;    // gốc cho Shift+click
    std::optional<uint32_t> focus;     // con trỏ bàn phím
};

struct PendingNavigation {
    Path    path;
    NavKind kind = NavKind::Open;
    bool    replaceCurrent = false;   // không đẩy currentPath vào backStack (ví dụ: thư mục đã mất)
    size_t  steps = 1;                // Back/Forward: số bước nhảy (menu lịch sử)
};

enum class ParentStatus : uint8_t { Checking, Available, Missing };

// Thư mục đang mở không còn truy cập được (bị xoá, mất quyền, mất mạng...).
// UI hiện thông báo kèm hai lựa chọn — xem TabManager::ResolveLostDirectory:
//   - "Lên thư mục cha": chỉ bật khi parentStatus == Available.
//   - "Đóng tab": chỉ bật khi TabManager::CanCloseTab(id).
// View cũ vẫn được giữ để người dùng còn thấy nội dung trước đó.
struct DirectoryLost {
    FsError             error;
    std::optional<Path> parent;                          // cha trực tiếp; nullopt nếu là root
    ParentStatus        parentStatus = ParentStatus::Checking;
};

enum class LostDirectoryAction : uint8_t { GoToParent, CloseTab };

struct TabState {
    TabId             id = 0;
    Path              currentPath;     // thư mục đã liệt kê thành công gần nhất
    std::vector<Path> backStack;
    std::vector<Path> forwardStack;

    SortSpec          sort;            // cấu hình người dùng chọn
    FilterSpec        filter;
    DirectoryView     view;            // những gì đang hiển thị (view.sort có thể tạm khác `sort`)
    Selection         selection;
    uint32_t          scrollTopRow = 0;   // theo hàng, không theo pixel

    LoadState         loadState = LoadState::Idle;
    // Lúc bắt đầu lần liệt kê đang chạy (loadState == Loading): UI hiện "đang tải" / "đang chờ" theo thời gian chờ.
    std::chrono::steady_clock::time_point loadStartedAt{};
    std::optional<FsError>           lastError;
    std::optional<DirectoryLost>     lost;         // có giá trị khi currentPath không còn truy cập được
    std::optional<PendingNavigation> pendingNav;
    std::optional<Utf8>              pendingFocusName;   // ví dụ: đi lên cha thì focus thư mục vừa rời
    uint64_t                         pendingGeneration = 0;
    CancellationSource               loadCancel;
    VirtualFS::SubscriptionId        watchSubscription = 0;
};

struct PaneState {
    std::vector<TabState> tabs;
    size_t activeTab = 0;
};

struct AppState {
    std::array<PaneState, 2> panes;   // index bằng PaneSide
    PaneSide activePane = PaneSide::Left;

    PaneState& Pane(PaneSide side) { return panes[static_cast<size_t>(side)]; }
    const PaneState& Pane(PaneSide side) const { return panes[static_cast<size_t>(side)]; }
};

struct TabManagerOptions {
    // Snapshot có ít mục hơn ngưỡng này được sort ngay trên UI thread; lớn hơn thì sort trên worker.
    size_t asyncSortThreshold = 20000;
    // Kiểu sắp xếp của một thư mục (thiết lập riêng từng thư mục — persist/FolderPrefs.h). Được gọi khi tab
    // ĐI TỚI thư mục khác (không gọi lúc Refresh) và trả về sort sẽ dùng; chưa đặt thì tab giữ sort của mình.
    std::function<SortSpec(const Path& dir)> sortForFolder;
};

class TabManager {
public:
    TabManager(VirtualFS& vfs, IAppHost& host, TabManagerOptions options = {});
    ~TabManager();   // huỷ các lần liệt kê đang chạy và đăng ký watcher

    TabManager(const TabManager&) = delete;
    TabManager& operator=(const TabManager&) = delete;

    const AppState& State() const noexcept { return state_; }
    const TabState* FindTab(TabId id) const;

    TabId NewTab(PaneSide side, const Path& path);
    bool  CanCloseTab(TabId id) const;   // false nếu là tab cuối cùng của panel
    bool  CloseTab(TabId id);
    // Kéo-thả tab: chuyển tab tới khe `slot` (0..số tab) của panel `side`, tính theo danh sách TRƯỚC khi
    // gỡ tab ra (cùng panel: khe ngay trước / sau chính nó = không đổi chỗ). Tab giữ nguyên lịch sử, vùng
    // chọn, lần liệt kê đang chạy; được kích hoạt và panel đích thành panel đang hoạt động.
    // false nếu không tìm thấy tab, hoặc tab là tab cuối của panel nguồn mà đích là panel khác.
    bool  MoveTab(TabId id, PaneSide side, size_t slot);

    // Xử lý khi thư mục đang mở bị mất (TabState::lost). Trả về false nếu lựa chọn không khả dụng.
    bool ResolveLostDirectory(TabId id, LostDirectoryAction action);
    void  ActivateTab(TabId id);
    void  SetActivePane(PaneSide side);

    void Navigate(TabId id, const Path& path);
    // steps > 1: nhảy thẳng tới mục thứ `steps` trong lịch sử (backStack.back() là bước 1).
    void GoBack(TabId id, size_t steps = 1);
    void GoForward(TabId id, size_t steps = 1);
    void GoUp(TabId id);
    void Refresh(TabId id);
    // Bỏ lần điều hướng đang chờ (ổ mạng chậm...): tab ở lại thư mục hiện tại, kết quả đến muộn bị bỏ qua.
    // false nếu tab không đang tải.
    bool CancelLoad(TabId id);

    void SetSort(TabId id, const SortSpec& sort);
    void SetFilter(TabId id, const FilterSpec& filter);
    void SetSelection(TabId id, Selection selection);
    void SetScrollTop(TabId id, uint32_t row);

private:
    struct TabLocation {
        PaneSide side;
        size_t   index;
    };

    std::optional<TabLocation> Locate(TabId id) const;
    TabState* Find(TabId id);

    void StartLoad(TabState& tab, const Path& path, NavKind kind);
    void RequestView(TabState& tab, SnapshotPtr snapshot);
    void OnViewReady(TabId id, uint64_t generation, Result<DirectoryView> result);
    void OnChanged(TabId id, Result<SnapshotPtr> updated);
    void MarkLost(TabState& tab, const FsError& error);
    void CommitNavigation(TabState& tab, const PendingNavigation& nav);
    void ApplyView(TabState& tab, DirectoryView view);
    void Resubscribe(TabState& tab);
    void ReleaseTab(TabState& tab);
    // Chỉ tab đang mở của mỗi panel theo dõi thay đổi "trực tiếp"; tab nền tạm dừng (không liệt kê lại),
    // được làm mới một lần khi được mở lại nếu thư mục đã đổi. Gọi sau mỗi lần activeTab thay đổi.
    bool IsShown(TabId id) const;
    void SyncWatchActivity();
    VirtualFS::ViewCallback ViewCallbackFor(TabId id);

    VirtualFS&        vfs_;
    IAppHost&         host_;
    TabManagerOptions options_;
    AppState          state_;
    TabId             nextTabId_ = 1;
    uint64_t          nextGeneration_ = 1;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);   // chặn callback sau khi bị huỷ
};
