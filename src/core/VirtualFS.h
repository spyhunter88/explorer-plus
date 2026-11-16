#pragma once
// Liệt kê thư mục nền, theo dõi thay đổi, và sắp xếp/lọc snapshot.
// Xem docs/ARCHITECTURE.md §6.3, §8.1, §8.2.
//
// LUỒNG: mọi hàm thành viên chỉ gọi từ UI thread; mọi callback chạy trên UI thread
// (qua IAppHost::PostToUI). I/O và sắp xếp chạy trên worker nội bộ.
// Sau khi VirtualFS bị huỷ, không callback nào còn được gọi.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "model/FileEntry.h"
#include "model/FsError.h"
#include "model/Path.h"
#include "util/CancellationToken.h"

class IFileSystem;
class IDirectoryWatcher;
class IAppHost;

enum class SortColumn : uint8_t { Name, Extension, Size, Modified };

struct SortSpec {
    SortColumn column = SortColumn::Name;
    bool descending = false;
    bool directoriesFirst = true;

    friend bool operator==(const SortSpec&, const SortSpec&) = default;
};

struct FilterSpec {
    Utf8 text;                // khớp chuỗi con, không phân biệt hoa thường (ASCII)
    bool showHidden = false;

    friend bool operator==(const FilterSpec&, const FilterSpec&) = default;
};

using SnapshotPtr = std::shared_ptr<const DirectorySnapshot>;

struct DirectoryView {
    SnapshotPtr           snapshot;
    std::vector<uint32_t> order;   // chỉ số vào snapshot->entries sau khi sort/filter
    SortSpec              sort;
    FilterSpec            filter;

    size_t RowCount() const noexcept { return order.size(); }
    const FileEntry& Row(size_t row) const { return snapshot->entries[order[row]]; }
    std::string_view RowName(size_t row) const { return snapshot->Name(Row(row)); }
};

// Hàm thuần, không trạng thái — chạy được trên mọi luồng.
// Tên được so sánh bằng sortKey của platform nếu có; nếu không, dùng so sánh tự nhiên
// không phân biệt hoa thường (ASCII): "file2" < "file10".
std::vector<uint32_t> BuildOrder(const DirectorySnapshot& snapshot, const SortSpec& sort,
                                 const FilterSpec& filter);

struct VirtualFSOptions {
    // I/O xếp hàng theo gốc đường dẫn (ổ đĩa / share): mỗi gốc tối đa perRootConcurrency việc cùng lúc,
    // nên ổ mạng chết không chặn điều hướng ở ổ khác. Sắp xếp (BuildView) chạy trên luồng riêng.
    size_t perRootConcurrency = 2;
    size_t maxIoThreads = 8;
    std::chrono::milliseconds debounce{100};   // gộp sự kiện watcher
    // Trần của debounce thích ứng: độ trễ = clamp(4 × thời gian lần liệt kê lại trước, debounce, maxDebounce).
    std::chrono::milliseconds maxDebounce{2000};
};

class VirtualFS {
public:
    VirtualFS(IFileSystem& fs, IDirectoryWatcher& watcher, IAppHost& host,
              VirtualFSOptions options = {});
    ~VirtualFS();   // huỷ đăng ký watcher, join worker. Gọi trên UI thread.

    VirtualFS(const VirtualFS&) = delete;
    VirtualFS& operator=(const VirtualFS&) = delete;

    // Callback luôn được gọi đúng một lần (kể cả khi bị huỷ: lỗi Cancelled),
    // trừ khi VirtualFS bị huỷ trước. `generation` được trả lại nguyên vẹn để
    // phía gọi bỏ qua kết quả đến muộn.
    using ViewCallback = std::function<void(uint64_t generation, Result<DirectoryView> result)>;

    // Liệt kê `dir` rồi sort/filter trên worker.
    void Load(const Path& dir, uint64_t generation, const SortSpec& sort, const FilterSpec& filter,
              CancellationToken cancel, ViewCallback onReady);

    // Sort/filter lại một snapshot có sẵn trên worker (dùng cho thư mục lớn).
    void BuildView(SnapshotPtr snapshot, uint64_t generation, const SortSpec& sort,
                   const FilterSpec& filter, CancellationToken cancel, ViewCallback onReady);

    // Nhận snapshot mới sau khi thư mục thay đổi trên đĩa (đã debounce, liệt kê lại toàn bộ).
    // Nếu liệt kê lại thất bại (thư mục bị xoá, mất quyền, mất mạng...), callback nhận lỗi.
    // Sau khi Unsubscribe trả về, callback của id đó không còn được gọi.
    //
    // Mọi Subscription của cùng một thư mục (so khớp theo IFileSystem::PathKey) dùng chung MỘT lần theo dõi
    // của OS và MỘT lần liệt kê lại; snapshot được phát tới từng Subscription.
    // Subscription tạm dừng (active = false, ví dụ tab đang ẩn) không kích hoạt việc liệt kê lại và không
    // nhận callback; nếu thư mục đổi trong lúc đó, bật lại (SetSubscriptionActive(id, true)) sẽ liệt kê lại
    // ngay một lần.
    using SubscriptionId = uint64_t;
    using ChangeCallback = std::function<void(Result<SnapshotPtr> updated)>;
    SubscriptionId Subscribe(const Path& dir, ChangeCallback onChanged, bool active = true);
    void Unsubscribe(SubscriptionId id);
    void SetSubscriptionActive(SubscriptionId id, bool active);

    // Kiểm tra `dir` còn tồn tại và là thư mục (Stat trên worker).
    void ProbeDirectory(const Path& dir, std::function<void(bool exists)> onResult);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
