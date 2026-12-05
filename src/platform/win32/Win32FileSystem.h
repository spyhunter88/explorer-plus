#pragma once
// IFileSystem cho Windows. Xem docs/ARCHITECTURE.md §7, §8.1, §9.
// An toàn khi gọi đồng thời từ nhiều luồng. Trạng thái chia sẻ duy nhất: nhật ký file tạm của copy (có khoá).

#include <atomic>
#include <memory>
#include <mutex>

#include "ports/IFileSystem.h"

namespace win32 { class UniqueHandle; }

class Win32FileSystem final : public IFileSystem {
public:
    Win32FileSystem();
    ~Win32FileSystem() override;

    Utf8 PathKey(const Path& path) const override;   // win32::PathKeyOf
    // Gốc ổ / share; thư mục đồng bộ cloud (OneDrive, Phone Link...) là vùng riêng "cloud:<khoá gốc>".
    Utf8 IoDomain(const Path& path) const override;
    Result<DirectorySnapshot> Enumerate(const Path& dir, const CancellationToken& cancel) override;
    Result<FileEntryDetails>  Stat(const Path& path) override;
    // File placeholder (EntryFlag_Offline) → NotSupported: đọc sẽ tải cả file về.
    Result<void> ReadContent(const Path& path, uint64_t maxBytes, const std::function<bool(std::string_view)>& sink,
                             const CancellationToken& cancel) override;
    Result<VolumeInfo>        GetVolume(const Path& path) override;

    // Đích ở ổ mạng / share / thư mục đồng bộ cloud: copy vào "<tên>.eptmp" cạnh đích rồi đổi tên khi xong, nên
    // mất mạng hay tắt app giữa chừng không bao giờ để lại một file dở mang tên thật. File tạm được ghi vào nhật ký
    // (SetStagingJournal) trước khi copy và gỡ khỏi nhật ký khi đã dọn; CleanupStaging() xoá những file còn sót.
    Result<void> Copy(const Path& src, const Path& dst, const CopyOptions& options, IProgressSink& progress,
                      const CancellationToken& cancel) override;
    Result<void> Move(const Path& src, const Path& dst, const MoveOptions& options, IProgressSink& progress,
                      const CancellationToken& cancel) override;
    Result<void> CopyLink(const Path& src, const Path& dst) override;
    Result<void> Trash(const Path& path) override;
    // Báo chỗ của từng mục trong Thùng rác (ITrashSink::OnItemTrashedAs) để hoàn tác được.
    Result<void> TrashMany(const std::vector<Path>& paths, ITrashSink& sink,
                           const CancellationToken& cancel) override;
    Result<void> RestoreFromTrash(const Path& trashed, const Path& original, bool overwrite) override;
    Result<void> Delete(const Path& path, const CancellationToken& cancel) override;
    Result<void> MakeDirectory(const Path& path) override;
    Result<void> Rename(const Path& path, std::string_view newName) override;

    static constexpr std::wstring_view kStagingSuffix = L".eptmp";
    // Thư mục nhật ký (ví dụ <thư mục dữ liệu>/staging); mỗi tiến trình ghi <pid>.txt của mình. Rỗng: không ghi
    // nhật ký (vẫn copy qua file tạm).
    void SetStagingJournalDir(const Path& dir);
    // Xoá các file tạm còn sót trong nhật ký của những tiến trình ĐÃ KẾT THÚC (bị tắt / mất mạng giữa lúc copy).
    // File không xoá được (share chưa nối lại) giữ trong nhật ký cho lần sau. Có thể chặn lâu ở share chết: gọi
    // trên luồng nền riêng. Trả về số file đã dọn.
    size_t CleanupStaging();
    // Test: copy qua file tạm cả với đích cục bộ.
    void SetStageAllCopies(bool on) { stageAll_ = on; }

private:
    bool ShouldStage(const Path& dst) const;
    void Journal(char op, const std::wstring& tempNative);

    std::mutex        journalMutex_;
    Path              journalDir_;
    Path              journal_;   // journalDir_/<pid>.txt
    std::unique_ptr<win32::UniqueHandle> journalHandle_;
    std::atomic<bool> stageAll_{false};
};
