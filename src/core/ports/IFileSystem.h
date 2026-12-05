#pragma once
// Port hệ thống file. Hiện thực trong platform/win32 và platform/macos.
// Xem docs/ARCHITECTURE.md §7.
//
// LUỒNG: mọi hàm có thể chặn (I/O) — chỉ gọi từ luồng nền, KHÔNG gọi từ UI thread.
// Hiện thực phải an toàn khi được gọi đồng thời từ nhiều luồng.

#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

#include "model/FileEntry.h"
#include "model/FsError.h"
#include "model/Path.h"
#include "util/CancellationToken.h"

enum class VolumeKind : uint8_t { Unknown, Ssd, Hdd, Removable, Network, Virtual };

struct VolumeInfo {
    // Định danh ổ VẬT LÝ (hai phân vùng cùng một ổ có cùng id). Dùng để chia hàng đợi job (§9, QĐ-5).
    // Ví dụ: "\\.\PhysicalDrive0", "disk1", "smb://server/share".
    Utf8       physicalId;
    Utf8       volumeId;           // định danh phân vùng/volume
    VolumeKind kind = VolumeKind::Unknown;
    bool       supportsClone = false;   // APFS clonefile / ReFS block clone
    uint64_t   totalBytes = 0;
    uint64_t   freeBytes  = 0;
};

struct CopyOptions {
    bool overwrite = false;        // false → trả AlreadyExists nếu đích đã tồn tại
    bool preferClone = true;       // dùng clone nếu cùng volume và được hỗ trợ
};

struct MoveOptions {
    bool overwrite = false;
};

// Platform gọi giữa các chunk khi copy/move.
// Hiện thực (trong JobQueue) ĐƯỢC PHÉP chặn ở đây để tạm dừng job.
class IProgressSink {
public:
    virtual ~IProgressSink() = default;
    virtual void OnProgress(uint64_t bytesDone, uint64_t bytesTotal) = 0;
};

// Báo từng mục của TrashMany xong (thành công hoặc lỗi), trên luồng gọi TrashMany.
// Hiện thực (trong JobQueue) ĐƯỢC PHÉP chặn ở đây để tạm dừng. Trả false để dừng phần còn lại (huỷ).
class ITrashSink {
public:
    virtual ~ITrashSink() = default;
    virtual bool OnItemDone(size_t index, const Result<void>& result) = 0;
    // Mục `index` vừa vào Thùng rác và nay nằm ở `trashed` (dùng cho RestoreFromTrash — hoàn tác). Platform biết
    // chỗ đó thì gọi TRƯỚC OnItemDone của cùng mục; không biết thì bỏ qua (mục đó không hoàn tác được).
    virtual void OnItemTrashedAs(size_t index, const Path& trashed) { (void)index; (void)trashed; }
};

class IFileSystem {
public:
    virtual ~IFileSystem() = default;

    // Vào Thùng rác nhiều mục một lần. Mỗi mục được báo đúng một lần qua sink (theo thứ tự bất kỳ),
    // trừ khi bị huỷ: khi đó trả Cancelled và các mục chưa xử lý không được báo.
    // Lỗi từng mục (kể cả NotSupported) đi qua sink, không làm dừng cả lô.
    // Mặc định gọi Trash() từng mục; platform nên gom lô (Windows: một IFileOperation cho nhiều mục —
    // mỗi IFileOperation tốn ~60 ms cố định, nên 30.000 mục lẻ từng cái một mất ~30 phút).
    virtual Result<void> TrashMany(const std::vector<Path>& paths, ITrashSink& sink, const CancellationToken& cancel) {
        for (size_t i = 0; i < paths.size(); ++i) {
            if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, paths[i]);
            if (!sink.OnItemDone(i, Trash(paths[i]))) return MakeFsError(FsErrorCode::Cancelled, paths[i]);
        }
        return {};
    }

    // Khoá để so sánh hai đường dẫn theo quy tắc của hệ thống file (hoa/thường, '/' cuối): hai đường dẫn
    // trỏ cùng một chỗ ⇔ cùng khoá (không tính liên kết, tên 8.3, subst). Thuần xử lý chuỗi, KHÔNG I/O —
    // ngoại lệ duy nhất của quy tắc "chỉ gọi từ luồng nền": gọi được từ mọi luồng, kể cả UI thread.
    virtual Utf8 PathKey(const Path& path) const { return DefaultPathKey(path); }
    // Vùng I/O của đường dẫn: mọi việc đọc nền (liệt kê, icon, mở file...) cùng vùng xếp chung một hàng đợi có
    // giới hạn, nên một vùng chậm hay chết (ổ mạng mất kết nối, điện thoại qua Wi-Fi) chỉ làm chậm chính nó.
    // Mặc định: gốc của PathKey ("C:/", "//server/share/", "/"; "" cho đường dẫn ảo như This PC).
    // Platform tách thêm vùng nằm TRONG một ổ nhưng có tốc độ khác hẳn (thư mục đồng bộ cloud: "cloud:<gốc>").
    // Như PathKey: thuần xử lý chuỗi + bảng có sẵn trong bộ nhớ, gọi được từ mọi luồng.
    virtual Utf8 IoDomain(const Path& path) const {
        const Utf8 key = PathKey(path);
        return key.substr(0, PathRootLength(key));
    }

    // Liệt kê một cấp. Snapshot trả về đã có sortKey và iconClass.
    // EntryFlag_Symlink chỉ dành cho LIÊN KẾT TÊN (symlink, junction): Core coi đó là mục lá, không đi vào trong.
    // Lỗi một phần (vài mục không đọc được) → vẫn trả snapshot, kèm partialError.
    // TODO: hỗ trợ trả snapshot từng phần cho thư mục rất lớn / ổ mạng (§8.1).
    virtual Result<DirectorySnapshot> Enumerate(const Path& dir, const CancellationToken& cancel) = 0;

    // Đọc tuần tự nội dung một file (tối đa maxBytes byte đầu) theo từng khối, gọi sink cho mỗi khối.
    // sink trả false → dừng sớm (không phải lỗi). Bị huỷ → Cancelled. Mặc định: NotSupported.
    virtual Result<void> ReadContent(const Path& path, uint64_t maxBytes,
                                     const std::function<bool(std::string_view)>& sink,
                                     const CancellationToken& cancel) {
        (void)maxBytes; (void)sink; (void)cancel;
        return MakeFsError(FsErrorCode::NotSupported, path);
    }

    virtual Result<FileEntryDetails> Stat(const Path& path) = 0;
    virtual Result<VolumeInfo>       GetVolume(const Path& path) = 0;

    // Copy MỘT FILE (không phải thư mục — JobQueue tự duyệt cây thư mục).
    // Đích đã tồn tại và !overwrite → AlreadyExists. Thư mục cha của đích phải tồn tại.
    // Bị huỷ giữa chừng → Cancelled, và platform xoá file đích ghi dở.
    virtual Result<void> Copy(const Path& src, const Path& dst, const CopyOptions& options,
                              IProgressSink& progress, const CancellationToken& cancel) = 0;

    // Đổi chỗ file HOẶC thư mục trong CÙNG volume (rename, gần như tức thì).
    // Khác volume → NotSupported (JobQueue sẽ copy + xoá). Đích tồn tại và !overwrite → AlreadyExists.
    // overwrite chỉ áp dụng cho file; với thư mục, platform trả AlreadyExists.
    virtual Result<void> Move(const Path& src, const Path& dst, const MoveOptions& options,
                              IProgressSink& progress, const CancellationToken& cancel) = 0;

    // Tạo lại liên kết `src` (symlink file, symlink thư mục, junction — mục có EntryFlag_Symlink) tại `dst`,
    // KHÔNG copy nội dung nơi nó trỏ tới. Đích đã tồn tại → AlreadyExists. Mặc định: NotSupported.
    virtual Result<void> CopyLink(const Path& src, const Path& dst) {
        (void)dst;
        return MakeFsError(FsErrorCode::NotSupported, src);
    }

    // Vào Thùng rác. Ổ không có Thùng rác (mạng, USB...) → NotSupported; KHÔNG được tự xoá vĩnh viễn.
    virtual Result<void> Trash(const Path& path) = 0;
    // Đưa mục `trashed` (chỗ ITrashSink::OnItemTrashedAs đã báo) từ Thùng rác về `original`. Thư mục cha của
    // `original` phải tồn tại. Đích đã tồn tại và !overwrite → AlreadyExists; overwrite chỉ áp dụng cho file.
    // Mục không còn trong Thùng rác (đã dọn / đã khôi phục) → NotFound. Mặc định: NotSupported.
    virtual Result<void> RestoreFromTrash(const Path& trashed, const Path& original, bool overwrite) {
        (void)original; (void)overwrite;
        return MakeFsError(FsErrorCode::NotSupported, trashed);
    }
    virtual Result<void> Delete(const Path& path, const CancellationToken& cancel) = 0;  // xoá vĩnh viễn, đệ quy
    // Không đặt tên CreateDirectory: windows.h định nghĩa macro CreateDirectory → CreateDirectoryW.
    virtual Result<void> MakeDirectory(const Path& path) = 0;   // đã tồn tại → AlreadyExists
    virtual Result<void> Rename(const Path& path, std::string_view newName) = 0;
};
