#include "macos/MacLaneLock.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <thread>

MacLaneLock::MacLaneLock() {
    const char* tmp = std::getenv("TMPDIR");
    dir_ = (tmp && *tmp) ? tmp : "/tmp";
    while (dir_.size() > 1 && dir_.back() == '/') dir_.pop_back();
    dir_ += "/ExplorerPlus.lanes";
    mkdir(dir_.c_str(), 0700);   // đã tồn tại cũng được
}

MacLaneLock::~MacLaneLock() {
    std::lock_guard lock(mutex_);
    for (auto& [key, fd] : held_) close(fd);   // close() nhả flock
    held_.clear();
}

std::string MacLaneLock::LockFile(const Utf8& key) const {
    // physicalId có thể chứa '/' ("net:/server/share") — không hợp lệ trong tên file.
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : key) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char name[64];
    std::snprintf(name, sizeof(name), "/lane-%016llx.lock", static_cast<unsigned long long>(h));
    return dir_ + name;
}

bool MacLaneLock::TryAcquire(const Utf8& key, std::chrono::milliseconds wait) {
    const int fd = open(LockFile(key).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return true;   // không tạo được file khoá: không chặn thao tác của người dùng
    const auto deadline = std::chrono::steady_clock::now() + wait;
    for (;;) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            std::lock_guard lock(mutex_);
            if (auto it = held_.find(key); it != held_.end()) close(it->second);   // không xảy ra: khoá độc quyền
            held_[key] = fd;
            return true;
        }
        if (errno != EWOULDBLOCK && errno != EINTR) {
            close(fd);
            return true;   // hệ thống file không hỗ trợ flock: như trên
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            close(fd);
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void MacLaneLock::Release(const Utf8& key) {
    int fd = -1;
    {
        std::lock_guard lock(mutex_);
        auto it = held_.find(key);
        if (it == held_.end()) return;
        fd = it->second;
        held_.erase(it);
    }
    flock(fd, LOCK_UN);
    close(fd);
}
