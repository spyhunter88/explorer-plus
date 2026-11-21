#pragma once
// IFileSystem cho macOS (POSIX + copyfile + NSFileManager). Xem docs/ARCHITECTURE.md §7, §8.1, §9.
// An toàn khi gọi đồng thời từ nhiều luồng (không có trạng thái chia sẻ).
//
// - Bundle (.app, .framework... — macos::IsPackageName) được báo là FILE (EntryFlag_Package, không có
//   EntryFlag_Directory) như Finder; Copy / Delete xử lý được cả cây thư mục của nó.
// - Symlink: EntryFlag_Symlink, kèm EntryFlag_Directory nếu nó trỏ tới thư mục (để mở được như Finder).
// - Thư mục ảo "mac:computer" và "mac:tag:<tên>" (macos/MacUtil.h): mục bên trong có tên = đường dẫn đầy đủ.
#include "ports/IFileSystem.h"

class MacFileSystem final : public IFileSystem {
public:
    Utf8 PathKey(const Path& path) const override;   // macos::PathKeyOf

    Result<DirectorySnapshot> Enumerate(const Path& dir, const CancellationToken& cancel) override;
    Result<FileEntryDetails>  Stat(const Path& path) override;
    Result<void> ReadContent(const Path& path, uint64_t maxBytes, const std::function<bool(std::string_view)>& sink,
                             const CancellationToken& cancel) override;
    Result<VolumeInfo> GetVolume(const Path& path) override;

    // copyfile(): clonefile trên APFS khi được (tức thì), giữ xattr / ACL / tag. Ghi đè: copy ra file tạm cạnh
    // đích rồi rename() thay thế, nên file cũ không mất khi copy hỏng giữa chừng.
    Result<void> Copy(const Path& src, const Path& dst, const CopyOptions& options, IProgressSink& progress,
                      const CancellationToken& cancel) override;
    Result<void> Move(const Path& src, const Path& dst, const MoveOptions& options, IProgressSink& progress,
                      const CancellationToken& cancel) override;
    Result<void> CopyLink(const Path& src, const Path& dst) override;
    // -[NSFileManager trashItemAtURL:]. Volume không có Thùng rác (ổ mạng, một số ổ FAT) → NotSupported.
    Result<void> Trash(const Path& path) override;
    Result<void> Delete(const Path& path, const CancellationToken& cancel) override;
    Result<void> MakeDirectory(const Path& path) override;
    Result<void> Rename(const Path& path, std::string_view newName) override;
};
