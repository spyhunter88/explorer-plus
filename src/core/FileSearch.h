#pragma once
// Tìm file theo tên (và tuỳ chọn theo nội dung text) trong một cây thư mục.
//
// LUỒNG: RunFileSearch chạy đồng bộ, chặn — chỉ gọi từ luồng nền. Kết quả được báo dần theo lô qua
// callback (trên chính luồng đó); UI tự đưa về UI thread bằng IAppHost::PostToUI.
//
// Duyệt theo chiều rộng (thư mục nông trước), nên kết quả gần thư mục gốc hiện ra trước.
// Không đi theo symlink / junction (tránh vòng lặp).

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "model/Path.h"
#include "ports/IFileSystem.h"
#include "util/CancellationToken.h"

struct SearchOptions {
    std::vector<Path> roots;   // các thư mục gốc, duyệt lần lượt (ví dụ mọi ổ đĩa khi tìm trong This PC)
    // Mẫu tên: nhiều mẫu cách nhau bởi ';'. Có '*' hoặc '?' → so khớp wildcard với cả tên;
    // không có → tên chứa chuỗi đó. Không phân biệt hoa thường. Rỗng → mọi tên (khi chỉ tìm nội dung).
    Utf8 namePattern;
    // Lọc thêm theo tên (sau namePattern), gọi trên luồng tìm kiếm. Rỗng → không lọc thêm.
    // Dùng cho Tìm nhanh (Ctrl+F): so khớp không phân biệt dấu do UI chuẩn hoá theo hệ điều hành.
    std::function<bool(std::string_view name)> nameFilter;
    // Chuỗi cần tìm trong nội dung file (UTF-8). Rỗng → không tìm theo nội dung.
    Utf8 contentText;
    bool caseSensitive = false;     // chỉ áp dụng cho nội dung
    // Số cấp thư mục con được duyệt: 0 = chỉ thư mục gốc, 1 = gốc + con trực tiếp...; < 0 = không giới hạn.
    int  maxDepth = -1;
    bool includeHidden = false;
    bool includeFolders = true;            // thư mục có tên khớp cũng là kết quả (khi không tìm nội dung)
    bool descendPackages = true;           // đi vào bundle macOS (.app...; EntryFlag_Package)
    uint64_t maxContentBytes = 32ull << 20; // file lớn hơn: bỏ qua khi tìm nội dung
    size_t maxResults = 10000;
};

struct SearchHit {
    Path     path;
    bool     directory = false;
    uint64_t size = 0;
    int64_t  modifiedTime = 0;   // Unix time, đơn vị 100ns
    int      depth = 0;          // 0 = nằm ngay trong thư mục gốc
    uint16_t flags = 0;          // EntryFlags của mục
    uint32_t iconClass = 0;      // FileEntry::iconClass (icon dùng chung theo đuôi file)
    uint32_t line = 0;           // dòng (từ 1) chứa nội dung khớp đầu tiên; 0 = khớp theo tên
    Utf8     snippet;            // đoạn văn bản quanh chỗ khớp (đã cắt gọn, một dòng)
};

struct SearchProgress {
    uint64_t foldersScanned = 0;
    uint64_t filesScanned = 0;
    uint64_t contentBytes = 0;   // tổng số byte nội dung đã đọc
    uint64_t hits = 0;
    uint64_t errors = 0;         // thư mục / file không đọc được
    Path     current;            // thư mục đang duyệt
};

enum class SearchEnd { Completed, Cancelled, LimitReached };

// Gọi theo lô (≈ mỗi 100 ms, hoặc khi kết thúc). `hits` có thể rỗng (chỉ cập nhật tiến độ).
using SearchReport = std::function<void(std::vector<SearchHit>&& hits, const SearchProgress& progress)>;

SearchEnd RunFileSearch(IFileSystem& fs, const SearchOptions& options, const CancellationToken& cancel,
                        const SearchReport& report);

// --- Dùng chung / để kiểm thử ---

// Đổi chữ hoa → thường tại chỗ cho ASCII, Latin-1, Latin mở rộng A/B, Latin mở rộng bổ sung (tiếng Việt),
// Hy Lạp, Cyrillic cơ bản. Giữ nguyên độ dài UTF-8 (chỉ ánh xạ trong cùng khối).
void FoldCaseUtf8(std::string& s);
// Tên `name` có khớp mẫu (xem SearchOptions::namePattern) không. `pattern` chưa fold.
bool MatchNamePattern(std::string_view name, std::string_view pattern);
