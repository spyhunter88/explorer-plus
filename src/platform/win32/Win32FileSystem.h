#pragma once
// IFileSystem cho Windows. Xem docs/ARCHITECTURE.md §7, §8.1, §9.
// An toàn khi gọi đồng thời từ nhiều luồng (không có trạng thái chia sẻ).

#include "ports/IFileSystem.h"

class Win32FileSystem final : public IFileSystem {
public:
    Utf8 PathKey(const Path& path) const override;   // win32::PathKeyOf
    Result<DirectorySnapshot> Enumerate(const Path& dir, const CancellationToken& cancel) override;
    Result<FileEntryDetails>  Stat(const Path& path) override;
    Result<void> ReadContent(const Path& path, uint64_t maxBytes, const std::function<bool(std::string_view)>& sink,
                             const CancellationToken& cancel) override;
    Result<VolumeInfo>        GetVolume(const Path& path) override;

    Result<void> Copy(const Path& src, const Path& dst, const CopyOptions& options, IProgressSink& progress,
                      const CancellationToken& cancel) override;
    Result<void> Move(const Path& src, const Path& dst, const MoveOptions& options, IProgressSink& progress,
                      const CancellationToken& cancel) override;
    Result<void> CopyLink(const Path& src, const Path& dst) override;
    Result<void> Trash(const Path& path) override;
    Result<void> TrashMany(const std::vector<Path>& paths, ITrashSink& sink,
                           const CancellationToken& cancel) override;
    Result<void> Delete(const Path& path, const CancellationToken& cancel) override;
    Result<void> MakeDirectory(const Path& path) override;
    Result<void> Rename(const Path& path, std::string_view newName) override;
};
