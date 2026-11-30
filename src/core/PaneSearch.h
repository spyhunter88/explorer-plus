#pragma once
// Tìm theo tên trong thư mục của một tab: ô tìm kiếm ở hàng điều hướng của panel, cạnh nút Làm mới.
// Dùng chung cho Windows và macOS. Xem docs/ARCHITECTURE.md §11.4.
//
// Mỗi lần gõ, UI gọi Start(). Lần tìm trước bị huỷ. Lần mới chờ `delayMs` (gõ liên tục chỉ tìm một lần),
// rồi chạy RunFileSearch trên một luồng riêng. Duyệt theo chiều rộng nên mục nông hiện trước. Kết quả về
// UI thread theo lô qua IAppHost::PostToUI, rồi gọi OnChanged.
//
// So khớp: mọi từ của truy vấn phải có trong tên (QuickMatchScore), so trên "khoá tìm kiếm" do platform tạo
// (KeyFn: chữ thường, bỏ dấu Latin; giữ nguyên chữ Hàn / Nhật / Trung — win32::SearchKey, macos::SearchKey).
// Không đi vào liên kết (symlink, junction; alias / .lnk là file thường nên cũng không được mở ra).
// Lọc theo loại (Tất cả / Thư mục / một đuôi file) chỉ lọc lại kết quả đã có, không tìm lại.
//
// LUỒNG: mọi hàm public chỉ gọi trên UI thread. Huỷ đối tượng = Shutdown(): huỷ và join các luồng
// (có thể phải chờ nếu luồng đang kẹt ở ổ mạng; khi đóng cửa sổ, gọi trong vùng có canh giờ).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#include "FileSearch.h"
#include "model/FileEntry.h"
#include "model/Path.h"
#include "ports/IAppHost.h"
#include "ports/IFileSystem.h"

// Lọc kết quả theo loại.
struct SearchTypeFilter {
    enum class Kind { All, Folders, Extension };
    Kind kind = Kind::All;
    Utf8 extension;   // Kind::Extension: đuôi file đã gập chữ thường, không có dấu chấm; rỗng = file không có đuôi

    static SearchTypeFilter All() { return {}; }
    static SearchTypeFilter Folders() { return {Kind::Folders, {}}; }
    static SearchTypeFilter Extension(Utf8 ext) { return {Kind::Extension, std::move(ext)}; }
    bool operator==(const SearchTypeFilter&) const = default;
};

struct ExtensionCount {
    Utf8   extension;   // như SearchTypeFilter::extension
    size_t count = 0;
};

// Đuôi file dùng để lọc: "Báo Cáo.PDF" → "pdf"; "Makefile", ".bashrc", "a." → "" (không có đuôi).
Utf8 FileExtensionKey(std::string_view name);
// Thư mục theo nghĩa của bộ lọc: bundle macOS (.app...) được tính là file, như Finder.
inline bool IsFolderHit(const SearchHit& h) { return h.directory && (h.flags & EntryFlag_Package) == 0; }
bool MatchesTypeFilter(const SearchHit& hit, const SearchTypeFilter& filter);

class PaneSearch {
public:
    // Khoá tìm kiếm của một tên (UTF-8). Gọi trên luồng tìm kiếm, nên phải là hàm thuần, an toàn đa luồng.
    using KeyFn = std::function<Utf8(std::string_view name)>;
    // IFileSystem cho một lần tìm (gọi trên UI thread, mỗi lần tìm một lần; dùng trên luồng tìm kiếm).
    using FsFactory = std::function<std::shared_ptr<IFileSystem>()>;

    static constexpr int kDefaultDepth = 3;   // SharedSettings::searchDepth mặc định

    struct Params {
        Path              root;          // thư mục của tab (để biết tab đã đi nơi khác chưa)
        std::vector<Path> roots;         // thư mục thật sự duyệt; rỗng = {root}. Ví dụ This PC → các ổ đĩa
        Utf8              query;         // chữ người dùng gõ (chưa chuẩn hoá)
        int               maxDepth = kDefaultDepth;   // số cấp thư mục con; < 0 = không giới hạn
        bool              includeHidden = false;
        bool              descendPackages = true;     // macOS: false — không đi vào .app
        size_t            maxResults = 5000;
        int               delayMs = 150;              // chờ gõ xong
    };

    PaneSearch(IAppHost& host, FsFactory fs, KeyFn key);
    ~PaneSearch();
    PaneSearch(const PaneSearch&) = delete;
    PaneSearch& operator=(const PaneSearch&) = delete;

    void SetOnChanged(std::function<void()> onChanged) { onChanged_ = std::move(onChanged); }

    // Truy vấn rỗng (chỉ khoảng trắng) → Clear(). Giữ nguyên bộ lọc loại.
    void Start(Params params);
    void Clear();                      // huỷ lần tìm, xoá kết quả và truy vấn (bộ lọc loại về All)
    void Shutdown();                   // huỷ và join mọi luồng; vẫn dùng tiếp được sau đó
    void Remove(const Path& path);     // bỏ một kết quả (vừa bị xoá / di chuyển từ app)
    bool Busy() const { return !workers_.empty(); }   // còn luồng chưa join (kể cả lần tìm đã huỷ)

    bool                 Active() const { return active_; }   // có truy vấn (đang tìm hoặc đã có kết quả)
    bool                 Running() const { return running_; }
    SearchEnd            End() const { return end_; }
    const Params&        CurrentParams() const { return params_; }
    const SearchProgress& Progress() const { return progress_; }

    const std::vector<SearchHit>& Hits() const { return hits_; }   // thứ tự tìm thấy
    const std::vector<uint32_t>&  Order() const { return order_; } // chỉ số vào Hits() sau khi lọc loại

    void                    SetTypeFilter(SearchTypeFilter filter);
    const SearchTypeFilter& TypeFilter() const { return filter_; }
    size_t                      FolderCount() const { return folders_; }
    size_t                      FileCount() const { return hits_.size() - folders_; }
    std::vector<ExtensionCount> Extensions() const;   // nhiều nhất trước, bằng nhau thì theo tên

private:
    struct Shared;
    struct Worker {
        std::shared_ptr<Shared> shared;
        std::thread             thread;
    };
    void Cancel();
    void Drain(const std::shared_ptr<Shared>& shared);
    void ReapWorkers(bool all);
    void Append(SearchHit&& hit);
    void RebuildOrder();

    IAppHost&             host_;
    FsFactory             fs_;
    KeyFn                 key_;
    std::function<void()> onChanged_;
    std::shared_ptr<int>  life_ = std::make_shared<int>(0);   // task đã post kiểm tra còn sống (weak_ptr)

    Params                  params_;
    bool                    active_ = false, running_ = false;
    SearchEnd               end_ = SearchEnd::Completed;
    SearchProgress          progress_;
    std::vector<SearchHit>  hits_;
    std::vector<uint32_t>   order_;
    SearchTypeFilter        filter_;
    size_t                  folders_ = 0;
    std::map<Utf8, size_t>  extensions_;   // file theo đuôi
    std::shared_ptr<Shared> current_;
    std::vector<Worker>     workers_;
};
