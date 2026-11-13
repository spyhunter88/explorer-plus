#pragma once
// Thư mục tạm thật trong %TEMP% cho test tích hợp. Tự xoá khi ra khỏi phạm vi.

#include <windows.h>

#include <atomic>
#include <fstream>
#include <string>

#include "win32/Win32FileSystem.h"
#include "win32/Win32Util.h"

class TempDir {
public:
    TempDir() {
        static std::atomic<int> counter{0};
        wchar_t buf[MAX_PATH + 1] = {};
        GetTempPathW(MAX_PATH, buf);
        std::wstring dir = buf;
        dir += L"dnfm_test_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(++counter) + L"_" +
               std::to_wstring(GetTickCount64());
        CreateDirectoryW(dir.c_str(), nullptr);
        path_ = win32::FromNativePath(dir);
    }

    ~TempDir() {
        Win32FileSystem fs;   // xoá an toàn: gỡ thuộc tính chỉ đọc, không đi vào junction
        (void)fs.Delete(path_, CancellationToken{});
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const Path& path() const { return path_; }
    Path operator/(const Utf8& relative) const { return Join(path_, relative); }

    void MakeDir(const Utf8& relative) const {
        CreateDirectoryW(win32::ToNativePath(*this / relative).c_str(), nullptr);
    }

    void WriteFile(const Utf8& relative, size_t bytes) const {
        std::ofstream out(win32::ToNativePath(*this / relative), std::ios::binary);
        std::string data(bytes, 'x');
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
    }

    bool Exists(const Utf8& relative) const {
        return GetFileAttributesW(win32::ToNativePath(*this / relative).c_str()) != INVALID_FILE_ATTRIBUTES;
    }

private:
    static Path Join(const Path& base, const Utf8& relative) {
        Path p = base;
        size_t start = 0;
        while (start <= relative.size()) {
            const size_t slash = relative.find('/', start);
            const size_t end = slash == Utf8::npos ? relative.size() : slash;
            if (end > start) p = p.Join(std::string_view(relative).substr(start, end - start));
            if (slash == Utf8::npos) break;
            start = slash + 1;
        }
        return p;
    }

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
