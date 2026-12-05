#pragma once
// IFileSystem giả, trong bộ nhớ. An toàn đa luồng.
// - Không tính sortKey (giống platform chưa hỗ trợ) → Core dùng so sánh tự nhiên.
// - File chỉ có kích thước, không có nội dung.
// - Giả lập được: độ trễ liệt kê, lỗi theo đường dẫn, nhiều volume/ổ vật lý, tốc độ copy.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <vector>

#include "ports/IFileSystem.h"

class FakeFileSystem : public IFileSystem {
public:
    FakeFileSystem() { nodes_["/"] = Node{true, 0, 0, 0}; }

    // ----- Dựng dữ liệu -----

    void AddDir(const Utf8& path, uint16_t flags = 0) {
        std::lock_guard lock(mutex_);
        nodes_[path] = Node{true, 0, 0, flags};
    }

    void AddFile(const Utf8& path, uint64_t size = 0, int64_t mtime = 0, uint16_t flags = 0) {
        std::lock_guard lock(mutex_);
        nodes_[path] = Node{false, size, mtime, flags};
    }

    // File có nội dung (cho ReadContent). Kích thước = độ dài nội dung.
    void AddTextFile(const Utf8& path, std::string content, uint16_t flags = 0) {
        std::lock_guard lock(mutex_);
        nodes_[path] = Node{false, content.size(), 0, flags};
        contents_[path] = std::move(content);
    }

    void Remove(const Utf8& path) {
        std::lock_guard lock(mutex_);
        RemoveLocked(path);
    }

    bool Exists(const Utf8& path) {
        std::lock_guard lock(mutex_);
        return nodes_.count(path) != 0;
    }

    std::optional<uint64_t> SizeOf(const Utf8& path) {
        std::lock_guard lock(mutex_);
        auto it = nodes_.find(path);
        if (it == nodes_.end() || it->second.isDir) return std::nullopt;
        return it->second.size;
    }

    // ----- Giả lập -----

    // Enumerate(dir) chờ `delay` (vẫn kiểm tra cancel) trước khi trả kết quả.
    void SetDelay(const Utf8& dir, std::chrono::milliseconds delay) {
        std::lock_guard lock(mutex_);
        delays_[dir] = delay;
    }

    // Enumerate(dir) luôn trả lỗi này.
    void SetError(const Utf8& dir, FsErrorCode code) {
        std::lock_guard lock(mutex_);
        errors_[dir] = code;
    }

    // Copy/Move/Trash/Delete/MakeDirectory trên `path` (nguồn) trả lỗi `times` lần; -1 = mãi mãi.
    void FailOp(const Utf8& path, FsErrorCode code, int times = -1) {
        std::lock_guard lock(mutex_);
        failures_[path] = {code, times};
    }

    // Chỉ Trash(path) trả lỗi này (Delete vẫn được) — giả lập ổ không có Thùng rác.
    void FailTrash(const Utf8& path, FsErrorCode code) {
        std::lock_guard lock(mutex_);
        trashFailures_[path] = code;
    }

    // Mọi đường dẫn dưới `prefix` thuộc volume này. Mặc định: physicalId "disk0", volumeId "vol0".
    void SetVolume(const Utf8& prefix, const Utf8& physicalId, const Utf8& volumeId) {
        std::lock_guard lock(mutex_);
        volumes_.push_back({prefix, physicalId, volumeId});
    }

    // Copy chia file thành chunk `chunkBytes`, mỗi chunk chờ `chunkDelay`.
    void SetCopySpeed(uint64_t chunkBytes, std::chrono::milliseconds chunkDelay) {
        std::lock_guard lock(mutex_);
        chunkBytes_ = std::max<uint64_t>(1, chunkBytes);
        chunkDelay_ = chunkDelay;
    }

    // Enumerate(dir) chặn tới khi ReleaseHangs(), bỏ qua token huỷ (lời gọi OS kẹt ở ổ mạng chết).
    void SetHang(const Utf8& dir) {
        std::lock_guard lock(mutex_);
        hangs_.insert(dir);
    }
    void ReleaseHangs() {
        {
            std::lock_guard lock(hangMutex_);
            hangsReleased_ = true;
        }
        hangCv_.notify_all();
    }
    std::atomic<int> hungEnumerate{0};   // số Enumerate đang kẹt
    // Mọi đường dẫn dưới `prefix` thuộc vùng I/O `domain` (IoDomain), ví dụ thư mục đồng bộ cloud trên "/".
    void SetDomain(const Utf8& prefix, const Utf8& domain) {
        std::lock_guard lock(mutex_);
        domains_.emplace_back(prefix, domain);
    }
    Utf8 IoDomain(const Path& path) const override {
        {
            std::lock_guard lock(mutex_);
            for (const auto& [prefix, domain] : domains_)
                if (path.Str() == prefix || path.Str().rfind(prefix + "/", 0) == 0) return domain;
        }
        return IFileSystem::IoDomain(path);
    }
    ~FakeFileSystem() override { ReleaseHangs(); }

    std::atomic<int> enumerateCalls{0};
    std::atomic<int> maxConcurrentEnumerate{0};   // số Enumerate chạy đồng thời lớn nhất
    std::atomic<int> enumerateInFlight_{0};
    std::atomic<int> copyCalls{0};
    std::atomic<int> moveCalls{0};

    std::vector<Utf8> Trashed() {
        std::lock_guard lock(mutex_);
        return trashed_;
    }

    // PathKey hạ chữ hoa ASCII (giả lập NTFS). Chỉ ảnh hưởng PathKey — việc tra nút vẫn so khớp chính xác.
    void SetCaseInsensitive(bool on) { caseInsensitive_ = on; }

    // ----- IFileSystem -----

    Utf8 PathKey(const Path& path) const override {
        Utf8 key = DefaultPathKey(path);
        if (caseInsensitive_)
            for (char& c : key) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        return key;
    }

    // Trả nội dung theo khối 7 byte (để thử chỗ khớp vắt qua hai khối).
    Result<void> ReadContent(const Path& path, uint64_t maxBytes, const std::function<bool(std::string_view)>& sink,
                             const CancellationToken& cancel) override {
        std::string content;
        {
            std::lock_guard lock(mutex_);
            auto it = contents_.find(path.Str());
            if (it == contents_.end()) return MakeFsError(FsErrorCode::NotFound, path);
            content = it->second.substr(0, static_cast<size_t>(std::min<uint64_t>(maxBytes, it->second.size())));
        }
        for (size_t i = 0; i < content.size(); i += 7) {
            if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, path);
            if (!sink(std::string_view(content).substr(i, 7))) break;
        }
        return {};
    }

    Result<DirectorySnapshot> Enumerate(const Path& dir, const CancellationToken& cancel) override {
        ++enumerateCalls;
        struct InFlight {
            FakeFileSystem& fs;
            explicit InFlight(FakeFileSystem& f) : fs(f) {
                const int now = ++fs.enumerateInFlight_;
                for (int m = fs.maxConcurrentEnumerate; now > m && !fs.maxConcurrentEnumerate.compare_exchange_weak(m, now);) {}
            }
            ~InFlight() { --fs.enumerateInFlight_; }
        } inFlight(*this);

        std::chrono::milliseconds delay{0};
        bool hang = false;
        {
            std::lock_guard lock(mutex_);
            if (auto it = delays_.find(dir.Str()); it != delays_.end()) delay = it->second;
            hang = hangs_.count(dir.Str()) != 0;
        }
        if (hang) {   // giống lời gọi OS kẹt ở ổ mạng chết: KHÔNG nhìn token huỷ
            ++hungEnumerate;
            std::unique_lock lock(hangMutex_);
            hangCv_.wait(lock, [this] { return hangsReleased_; });
            --hungEnumerate;
        }
        const auto until = std::chrono::steady_clock::now() + delay;
        while (std::chrono::steady_clock::now() < until) {
            if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dir);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        std::lock_guard lock(mutex_);
        if (auto it = errors_.find(dir.Str()); it != errors_.end()) return MakeFsError(it->second, dir);
        auto self = nodes_.find(dir.Str());
        if (self == nodes_.end()) return MakeFsError(FsErrorCode::NotFound, dir);
        if (!self->second.isDir) return MakeFsError(FsErrorCode::InvalidName, dir);

        DirectorySnapshot snap;
        snap.path = dir;
        for (const auto& [p, node] : nodes_) {
            const Path child(p);
            if (!(child.Parent() == dir)) continue;
            const std::string_view name = child.FileName();
            FileEntry e;
            e.nameOffset = static_cast<uint32_t>(snap.nameArena.size());
            e.nameLength = static_cast<uint16_t>(name.size());
            e.flags = FlagsOf(node);
            e.size = node.size;
            e.modifiedTime = node.mtime;
            snap.nameArena.append(name);
            snap.entries.push_back(e);
        }
        return snap;
    }

    Result<FileEntryDetails> Stat(const Path& path) override {
        std::lock_guard lock(mutex_);
        auto it = nodes_.find(path.Str());
        if (it == nodes_.end()) return MakeFsError(FsErrorCode::NotFound, path);
        FileEntryDetails d;
        d.path = path;
        d.flags = FlagsOf(it->second);
        d.size = it->second.size;
        d.modifiedTime = it->second.mtime;
        return d;
    }

    Result<VolumeInfo> GetVolume(const Path& path) override {
        std::lock_guard lock(mutex_);
        return VolumeOf(path);
    }

    Result<void> Copy(const Path& src, const Path& dst, const CopyOptions& options, IProgressSink& progress,
                      const CancellationToken& cancel) override {
        ++copyCalls;
        Node source;
        uint64_t chunk;
        std::chrono::milliseconds delay;
        {
            std::lock_guard lock(mutex_);
            if (auto f = TakeFailure(src.Str())) return MakeFsError(*f, src);
            auto s = nodes_.find(src.Str());
            if (s == nodes_.end()) return MakeFsError(FsErrorCode::NotFound, src);
            if (s->second.isDir) return MakeFsError(FsErrorCode::NotSupported, src);
            if (!ParentIsDirLocked(dst)) return MakeFsError(FsErrorCode::NotFound, dst);
            if (auto d = nodes_.find(dst.Str()); d != nodes_.end() && (!options.overwrite || d->second.isDir))
                return MakeFsError(FsErrorCode::AlreadyExists, dst);
            source = s->second;
            chunk = chunkBytes_;
            delay = chunkDelay_;
        }

        // Không giữ khoá khi gọi progress: JobQueue có thể chặn ở đó để tạm dừng.
        uint64_t done = 0;
        progress.OnProgress(0, source.size);
        while (done < source.size) {
            if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);
            if (delay.count() > 0) std::this_thread::sleep_for(delay);
            done = std::min(source.size, done + chunk);
            progress.OnProgress(done, source.size);
        }
        if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);

        std::lock_guard lock(mutex_);
        nodes_[dst.Str()] = Node{false, source.size, source.mtime, source.flags};
        return {};
    }

    Result<void> Move(const Path& src, const Path& dst, const MoveOptions& options, IProgressSink&,
                      const CancellationToken&) override {
        ++moveCalls;
        std::lock_guard lock(mutex_);
        if (auto f = TakeFailure(src.Str())) return MakeFsError(*f, src);
        auto s = nodes_.find(src.Str());
        if (s == nodes_.end()) return MakeFsError(FsErrorCode::NotFound, src);
        if (VolumeOf(src).volumeId != VolumeOf(dst).volumeId) return MakeFsError(FsErrorCode::NotSupported, src);
        if (!ParentIsDirLocked(dst)) return MakeFsError(FsErrorCode::NotFound, dst);
        if (auto d = nodes_.find(dst.Str()); d != nodes_.end()) {
            if (!options.overwrite || d->second.isDir || s->second.isDir)
                return MakeFsError(FsErrorCode::AlreadyExists, dst);
        }

        const Utf8 from = src.Str();
        const Utf8 prefix = from + "/";
        std::vector<std::pair<Utf8, Node>> moved;
        for (auto it = nodes_.begin(); it != nodes_.end();) {
            if (it->first == from) {
                moved.emplace_back(dst.Str(), it->second);
                it = nodes_.erase(it);
            } else if (it->first.rfind(prefix, 0) == 0) {
                moved.emplace_back(dst.Str() + it->first.substr(from.size()), it->second);
                it = nodes_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& [p, n] : moved) nodes_[p] = n;
        return {};
    }

    // Mục vào Thùng rác được giữ (kèm nút con) ở "/$trash/<số>/<tên>" — ngoài cây, Enumerate không thấy — để
    // RestoreFromTrash trả về được. TrashMany báo chỗ đó qua ITrashSink::OnItemTrashedAs; Trash() lẻ thì không.
    Result<void> Trash(const Path& p) override {
        Path unused;
        return TrashTo(p, unused);
    }

    Result<void> TrashMany(const std::vector<Path>& paths, ITrashSink& sink, const CancellationToken& cancel) override {
        for (size_t i = 0; i < paths.size(); ++i) {
            if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, paths[i]);
            Path where;
            Result<void> r = TrashTo(paths[i], where);
            if (r && reportTrashLocation_) sink.OnItemTrashedAs(i, where);
            if (!sink.OnItemDone(i, r)) return MakeFsError(FsErrorCode::Cancelled, paths[i]);
        }
        return {};
    }

    Result<void> RestoreFromTrash(const Path& trashed, const Path& original, bool overwrite) override {
        ++restoreCalls;
        std::lock_guard lock(mutex_);
        auto self = trash_.find(trashed.Str());
        if (self == trash_.end()) return MakeFsError(FsErrorCode::NotFound, original);
        if (!ParentIsDirLocked(original)) return MakeFsError(FsErrorCode::NotFound, original);
        if (auto d = nodes_.find(original.Str()); d != nodes_.end()) {
            if (!overwrite || d->second.isDir || self->second.isDir) return MakeFsError(FsErrorCode::AlreadyExists, original);
        }
        const Utf8 from = trashed.Str(), prefix = from + "/";
        for (auto it = trash_.begin(); it != trash_.end();) {
            if (it->first == from || it->first.rfind(prefix, 0) == 0) {
                nodes_[original.Str() + it->first.substr(from.size())] = it->second;
                it = trash_.erase(it);
            } else {
                ++it;
            }
        }
        return {};
    }

    // false: TrashMany không báo chỗ trong Thùng rác (giống platform không biết) → không hoàn tác được.
    void SetReportTrashLocation(bool on) { reportTrashLocation_ = on; }
    // Giả lập người dùng dọn Thùng rác.
    void EmptyTrash() {
        std::lock_guard lock(mutex_);
        trash_.clear();
    }
    std::atomic<int> restoreCalls{0};

    // Xoá một liên kết (EntryFlag_Symlink) chỉ gỡ chính nó; các nút "bên dưới" nó (nội dung nhìn qua liên kết)
    // cũng biến mất khỏi cây, nhưng Deleted() chỉ ghi đường dẫn được gọi — test dựa vào đó để biết Core có
    // xoá xuyên qua liên kết hay không.
    Result<void> Delete(const Path& p, const CancellationToken&) override {
        std::lock_guard lock(mutex_);
        if (auto f = TakeFailure(p.Str())) return MakeFsError(*f, p);
        if (!nodes_.count(p.Str())) return MakeFsError(FsErrorCode::NotFound, p);
        RemoveLocked(p.Str());
        deleted_.push_back(p.Str());
        return {};
    }

    Result<void> CopyLink(const Path& src, const Path& dst) override {
        std::lock_guard lock(mutex_);
        if (auto f = TakeFailure(src.Str())) return MakeFsError(*f, src);
        auto s = nodes_.find(src.Str());
        if (s == nodes_.end()) return MakeFsError(FsErrorCode::NotFound, src);
        if (!(s->second.flags & EntryFlag_Symlink)) return MakeFsError(FsErrorCode::InvalidName, src);
        if (!ParentIsDirLocked(dst)) return MakeFsError(FsErrorCode::NotFound, dst);
        if (nodes_.count(dst.Str())) return MakeFsError(FsErrorCode::AlreadyExists, dst);
        nodes_[dst.Str()] = s->second;   // chỉ chính liên kết, không có nút con
        copiedLinks_.push_back(src.Str());
        return {};
    }

    std::vector<Utf8> Deleted() {
        std::lock_guard lock(mutex_);
        return deleted_;
    }

    std::vector<Utf8> CopiedLinks() {
        std::lock_guard lock(mutex_);
        return copiedLinks_;
    }

    Result<void> MakeDirectory(const Path& p) override {
        std::lock_guard lock(mutex_);
        if (auto f = TakeFailure(p.Str())) return MakeFsError(*f, p);
        if (nodes_.count(p.Str())) return MakeFsError(FsErrorCode::AlreadyExists, p);
        if (!ParentIsDirLocked(p)) return MakeFsError(FsErrorCode::NotFound, p);
        nodes_[p.Str()] = Node{true, 0, 0, 0};
        return {};
    }

    // Đổi tên trong cùng thư mục (kéo theo các nút con). Đích tồn tại → AlreadyExists.
    Result<void> Rename(const Path& p, std::string_view newName) override {
        std::lock_guard lock(mutex_);
        if (auto f = TakeFailure(p.Str())) return MakeFsError(*f, p);
        if (!nodes_.count(p.Str())) return MakeFsError(FsErrorCode::NotFound, p);
        const auto parent = p.Parent();
        if (!parent) return MakeFsError(FsErrorCode::InvalidName, p);
        const Utf8 to = parent->Join(newName).Str();
        if (nodes_.count(to)) return MakeFsError(FsErrorCode::AlreadyExists, Path(to));
        const Utf8 from = p.Str(), prefix = from + "/";
        std::vector<std::pair<Utf8, Node>> moved;
        for (auto it = nodes_.begin(); it != nodes_.end();) {
            if (it->first == from || it->first.rfind(prefix, 0) == 0) {
                moved.emplace_back(to + it->first.substr(from.size()), it->second);
                it = nodes_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& [k, n] : moved) nodes_[k] = n;
        return {};
    }

private:
    std::map<Utf8, std::string> contents_;

    struct Node {
        bool     isDir = false;
        uint64_t size = 0;
        int64_t  mtime = 0;
        uint16_t flags = 0;
    };

    struct Failure {
        FsErrorCode code;
        int         remaining;   // -1 = mãi mãi
    };

    struct Volume {
        Utf8 prefix;
        Utf8 physicalId;
        Utf8 volumeId;
    };

    static uint16_t FlagsOf(const Node& n) {
        return static_cast<uint16_t>(n.flags | (n.isDir ? EntryFlag_Directory : 0));
    }

    Result<void> TrashTo(const Path& p, Path& where) {
        std::lock_guard lock(mutex_);
        if (auto it = trashFailures_.find(p.Str()); it != trashFailures_.end()) return MakeFsError(it->second, p);
        if (auto f = TakeFailure(p.Str())) return MakeFsError(*f, p);
        if (!nodes_.count(p.Str())) return MakeFsError(FsErrorCode::NotFound, p);
        where = Path("/$trash/" + std::to_string(++trashCounter_) + "/" + Utf8(p.FileName()));
        const Utf8 from = p.Str(), prefix = from + "/";
        for (const auto& [k, n] : nodes_)
            if (k == from || k.rfind(prefix, 0) == 0) trash_[where.Str() + k.substr(from.size())] = n;
        RemoveLocked(p.Str());
        trashed_.push_back(p.Str());
        return {};
    }

    void RemoveLocked(const Utf8& path) {
        const Utf8 prefix = path + "/";
        for (auto it = nodes_.begin(); it != nodes_.end();) {
            if (it->first == path || it->first.rfind(prefix, 0) == 0) it = nodes_.erase(it);
            else ++it;
        }
    }

    bool ParentIsDirLocked(const Path& p) {
        auto parent = p.Parent();
        if (!parent) return false;
        auto it = nodes_.find(parent->Str());
        return it != nodes_.end() && it->second.isDir;
    }

    std::optional<FsErrorCode> TakeFailure(const Utf8& path) {
        auto it = failures_.find(path);
        if (it == failures_.end() || it->second.remaining == 0) return std::nullopt;
        if (it->second.remaining > 0) --it->second.remaining;
        return it->second.code;
    }

    VolumeInfo VolumeOf(const Path& path) {
        VolumeInfo v;
        v.physicalId = "disk0";
        v.volumeId = "vol0";
        size_t best = 0;
        for (const Volume& vol : volumes_) {
            const Utf8& s = path.Str();
            const bool match = s == vol.prefix ||
                               (s.rfind(vol.prefix + "/", 0) == 0);
            if (match && vol.prefix.size() > best) {
                best = vol.prefix.size();
                v.physicalId = vol.physicalId;
                v.volumeId = vol.volumeId;
            }
        }
        return v;
    }

    mutable std::mutex mutex_;
    std::set<Utf8> hangs_;
    std::vector<std::pair<Utf8, Utf8>> domains_;
    std::mutex hangMutex_;
    std::condition_variable hangCv_;
    bool hangsReleased_ = false;
    std::map<Utf8, Node> nodes_;
    std::map<Utf8, std::chrono::milliseconds> delays_;
    std::map<Utf8, FsErrorCode> errors_;
    std::map<Utf8, Failure> failures_;
    std::map<Utf8, FsErrorCode> trashFailures_;
    std::vector<Volume> volumes_;
    std::vector<Utf8> trashed_;
    std::map<Utf8, Node> trash_;   // "/$trash/<số>/<tên>[/...]" → nút
    int trashCounter_ = 0;
    std::atomic<bool> reportTrashLocation_{true};
    std::vector<Utf8> deleted_;
    std::vector<Utf8> copiedLinks_;
    std::atomic<bool> caseInsensitive_{false};
    uint64_t chunkBytes_ = 1 << 20;
    std::chrono::milliseconds chunkDelay_{0};
};
