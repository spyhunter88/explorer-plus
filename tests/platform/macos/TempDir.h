#pragma once
// Thư mục tạm thật trong $TMPDIR cho test tích hợp macOS. Tự xoá khi ra khỏi phạm vi.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <climits>
#include <cstdlib>
#include <string>

#include "macos/MacFileSystem.h"

class TempDir {
public:
    TempDir() {
        const char* tmp = std::getenv("TMPDIR");
        std::string base = (tmp && *tmp) ? tmp : "/tmp";
        while (base.size() > 1 && base.back() == '/') base.pop_back();
        std::string pattern = base + "/dnfm_test_XXXXXX";
        if (mkdtemp(pattern.data())) {
            // /var → /private/var: dùng đường dẫn thật để so được với đường dẫn hệ thống trả về.
            char real[PATH_MAX];
            path_ = Path(realpath(pattern.c_str(), real) ? std::string(real) : pattern);
        }
    }
    ~TempDir() {
        MacFileSystem fs;   // xoá an toàn: không đi theo symlink
        if (!path_.Empty()) (void)fs.Delete(path_, CancellationToken{});
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const Path& path() const { return path_; }
    Path operator/(const Utf8& relative) const { return Path(path_.Str() + "/" + relative); }

    void MakeDir(const Utf8& relative) const { mkdir((*this / relative).Str().c_str(), 0755); }

    void WriteFile(const Utf8& relative, size_t bytes, char fill = 'x') const {
        const int fd = open((*this / relative).Str().c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return;
        std::string data(bytes, fill);
        (void)!write(fd, data.data(), data.size());
        close(fd);
    }

    bool Exists(const Utf8& relative) const {
        struct stat st;
        return lstat((*this / relative).Str().c_str(), &st) == 0;
    }

    off_t SizeOf(const Utf8& relative) const {
        struct stat st;
        return lstat((*this / relative).Str().c_str(), &st) == 0 ? st.st_size : -1;
    }

private:
    Path path_;
};

// IProgressSink ghi lại tiến độ, có thể huỷ ở lần gọi đầu tiên.
class RecordingSink : public IProgressSink {
public:
    explicit RecordingSink(CancellationSource* cancelOnFirstCall = nullptr) : cancel_(cancelOnFirstCall) {}
    void OnProgress(uint64_t done, uint64_t total) override {
        ++calls;
        lastDone = done;
        lastTotal = total;
        if (cancel_) cancel_->Cancel();
    }
    int      calls = 0;
    uint64_t lastDone = 0;
    uint64_t lastTotal = 0;

private:
    CancellationSource* cancel_;
};
