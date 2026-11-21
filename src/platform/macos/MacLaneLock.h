#pragma once
// ILaneLock cho macOS: flock() trên một file khoá cho mỗi ổ vật lý, trong thư mục tạm của người dùng
// ($TMPDIR/ExplorerPlus.lanes/). flock gắn với file đang mở: tiến trình bị kết thúc đột ngột thì hệ điều hành
// tự nhả khoá. Hai cửa sổ trong CÙNG một tiến trình cũng loại trừ nhau (mỗi lần giành khoá mở một fd riêng).
#include <map>
#include <mutex>
#include <string>

#include "ports/ILaneLock.h"

class MacLaneLock final : public ILaneLock {
public:
    MacLaneLock();
    ~MacLaneLock() override;

    MacLaneLock(const MacLaneLock&) = delete;
    MacLaneLock& operator=(const MacLaneLock&) = delete;

    bool TryAcquire(const Utf8& key, std::chrono::milliseconds wait) override;
    void Release(const Utf8& key) override;

    // Đường dẫn file khoá của một lane (để test): <thư mục>/lane-<FNV-1a 64 bit của key, hex>.lock
    std::string LockFile(const Utf8& key) const;

private:
    std::string           dir_;
    std::mutex            mutex_;
    std::map<Utf8, int>   held_;   // key → fd đang giữ khoá (khoá độc quyền: mỗi key tối đa một fd)
};
