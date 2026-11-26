#pragma once
// Các FILE người dùng đã mở từ app (usage.txt) — nguồn cho danh sách "hay dùng" của Tìm nhanh (Ctrl+F).
// Chỉ có mô hình + parse / serialize; đọc / ghi file trong khoá liên tiến trình ở ui/ (ui/win32/Settings.h).
//
// Xếp hạng theo "frecency" (vừa hay dùng vừa dùng gần đây, giống thanh địa chỉ của Firefox): số lần mở nhân
// với trọng số theo tuổi của lần mở gần nhất. Một file mở 30 lần cách đây nửa năm xếp sau file mở 5 lần tuần này.
//
// Thời gian là Unix time (giây) do phía gọi truyền vào — Core không đọc đồng hồ.
// Khoá so khớp là IFileSystem::PathKey (Windows: không phân biệt hoa thường), phía gọi truyền vào.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "persist/FolderPrefs.h"   // PathKeyFn
#include "model/Path.h"
struct FileUse {
    Utf8     key;            // PathKey của `path`
    Path     path;
    uint32_t opens = 0;
    int64_t  lastUsed = 0;   // Unix time, giây
};
struct FileUsage {
    static constexpr size_t kMaxItems = 300;
    std::vector<FileUse> items;
    const FileUse* Find(std::string_view key) const;
    // File vừa được mở: tạo mục nếu chưa có, cộng số lần mở, cập nhật lần dùng.
    void NoteOpen(const Path& path, Utf8 key, int64_t now, uint32_t times = 1);
    // Người dùng bỏ file khỏi danh sách (hoặc file không còn). false: không có mục đó.
    bool Remove(std::string_view key);
    // Giữ `maxItems` mục có điểm cao nhất; thứ tự tương đối không đổi.
    void Prune(int64_t now, size_t maxItems = kMaxItems);
};
// Điểm frecency của một mục tại thời điểm `now` (càng lớn càng nên hiện trước).
double FrecencyScore(const FileUse& use, int64_t now);
// Tối đa `limit` mục, điểm giảm dần (bằng điểm: dùng gần đây hơn trước).
std::vector<const FileUse*> RankByFrecency(const FileUsage& usage, int64_t now, size_t limit);
FileUsage   ParseFileUsage(std::string_view text, const PathKeyFn& key = {});
std::string SerializeFileUsage(const FileUsage& usage);
