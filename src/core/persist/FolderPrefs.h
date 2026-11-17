#pragma once
// Thiết lập riêng của TỪNG THƯ MỤC (folders.txt): hiện chỉ có kiểu sắp xếp. Xem docs/ARCHITECTURE.md §11.1, §12.
// Chỉ có mô hình + parse / serialize; đọc / ghi file trong khoá liên tiến trình ở ui/ (ui/win32/Settings.h).
//
// Danh sách là một CACHE có giới hạn (kMaxItems): thư mục được ghi nhận ngay từ lần đầu mở, mỗi lần mở cộng
// `opens`. Khi quá giới hạn, Prune giữ lại các mục được bảo vệ (Quick access, thư mục đã ghim) rồi tới các
// thư mục hay dùng / dùng gần đây nhất, nên thiết lập của những thư mục quen vẫn còn sau nhiều tháng.
//
// Khoá so khớp là IFileSystem::PathKey (Windows: không phân biệt hoa thường) — phía gọi truyền vào, Core
// không biết quy tắc của hệ điều hành.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "VirtualFS.h"   // SortSpec
#include "model/Path.h"

struct FolderPref {
    Utf8     key;            // PathKey của `path`
    Path     path;           // dạng để ghi ra file và hiện cho người dùng
    SortSpec sort;
    bool     hasSort = false;   // false: chỉ ghi nhận là đã mở, chưa đổi kiểu sắp xếp
    uint32_t opens = 0;         // số lần thư mục được mở (thư mục "hay dùng")
    uint64_t stamp = 0;         // lần dùng gần nhất, theo đồng hồ logic của store
};

struct FolderPrefs {
    static constexpr size_t kMaxItems = 500;

    std::vector<FolderPref> items;
    uint64_t                clock = 1;   // tăng mỗi lần một mục được dùng

    const FolderPref*       Find(std::string_view key) const;
    std::optional<SortSpec> SortFor(std::string_view key) const;   // nullopt: thư mục chưa có thiết lập riêng

    // Thư mục vừa được mở `times` lần: tạo mục nếu chưa có, cộng số lần mở, đánh dấu vừa dùng.
    void NoteOpens(const Path& path, Utf8 key, uint32_t times = 1);
    // Người dùng chọn kiểu sắp xếp cho thư mục này.
    void SetSort(const Path& path, Utf8 key, const SortSpec& sort);

    // Giới hạn số mục: giữ mọi mục có khoá trong `keep` (Quick access, đã ghim), sau đó các mục còn lại theo
    // thứ tự hay dùng → dùng gần đây, tới khi đủ `maxItems`. Giữ nguyên thứ tự tương đối của phần được giữ.
    void Prune(const std::vector<Utf8>& keep, size_t maxItems = kMaxItems);

private:
    FolderPref& Ensure(const Path& path, Utf8 key);
};

// `key`: hàm tính PathKey (rỗng → DefaultPathKey).
using PathKeyFn = std::function<Utf8(const Path&)>;
FolderPrefs ParseFolderPrefs(std::string_view text, const PathKeyFn& key = {});
std::string SerializeFolderPrefs(const FolderPrefs& prefs);
