# Hướng dẫn Kiến trúc Dual-Native cho File Manager

> Tài liệu kiến trúc chi tiết (threading, ownership, encoding, luồng dữ liệu, xử lý lỗi, mục tiêu hiệu năng) nằm ở [docs/ARCHITECTURE.md](../../docs/ARCHITECTURE.md). Interface ở mục 2 dưới đây đã được thay bằng thiết kế trong §7 của tài liệu đó.
>
> Tình trạng tương thích hiện tại của từng nền tảng: [README.md](README.md) trong thư mục này. Lệnh build mới nhất: [Windows](../DEVELOPMENT.md), [macOS](MACOS.md); các lệnh ở mục 3 dưới đây là bản gốc, giữ lại để tham khảo.

Dự án này sử dụng kiến trúc kết hợp **C++20 (Core)** và **Dual UI (Direct2D cho Windows, AppKit/Metal cho macOS)** để đạt được tốc độ cao nhất (ngang File Pilot).

## 1. Cấu trúc thư mục chuẩn

```text
/src
 ├── /core                  # 100% Standard C++20. KHÔNG dùng Windows API hay macOS API tại đây.
 │    ├── VirtualFS.h/cpp   # Quản lý mảng file, thư mục ảo
 │    ├── JobQueue.h/cpp    # Thread pool xử lý I/O nền (Wait 1-by-1)
 │    ├── TabManager.h/cpp  # Quản lý Tabs, side-by-side view
 │    └── IPlatform.h       # Interface Cầu nối giữa Core và UI
 │
 ├── /platform              # Gọi API hệ thống cấp thấp
 │    ├── /win32            # C++ Windows API (ReadDirectoryChangesW, OLE, Pipes)
 │    └── /macos            # Objective-C++ (FSEvents, NSWorkspace)
 │
 ├── /ui                    # Xử lý giao diện
 │    ├── /win32            # C++ Direct2D, DirectWrite, WIC
 │    └── /macos            # Objective-C++ AppKit, CoreGraphics
 └── CMakeLists.txt         # Quản lý dự án
```

## 2. Giao thức Interface (`src/core/IPlatform.h`)

Để đảm bảo Core và UI chạy mượt mà, bạn cần tuân thủ cấu trúc Interface. UI gọi Core để xử lý logic, Core gọi ngược lại UI qua Callback để vẽ.

```cpp
#pragma once
#include <string>
#include <vector>

struct FileItem {
    std::wstring name;
    uint64_t size;
    bool isDirectory;
    void* osSpecificHandle; // Lưu PIDL (Win) hoặc ID (Mac) để truy xuất tức thì
};

// Giao diện mà UI phải thực thi (Core sẽ gọi)
class IUIBackend {
public:
    virtual void RequestRenderFrame() = 0; 
    virtual void OnProgressUpdate(float percentage, float mbps) = 0; 
    virtual void DrawThumbnail(void* osSpecificHandle, int x, int y) = 0; 
};

// Giao diện mà OS/Platform phải thực thi (UI hoặc Core sẽ gọi)
class IOSBackend {
public:
    virtual std::vector<FileItem> ListDirectoryFast(const std::wstring& path) = 0;
    virtual void OpenNativeContextMenu(void* osSpecificHandle, int x, int y) = 0;
    virtual void ExtractIconToGPU(void* osSpecificHandle) = 0; 
    virtual bool CheckSingleInstanceIPC(const std::wstring& pathArg) = 0;
};
```

## 3. Workflow phát triển với AI

0. Hiện mặc định chỉ build core + test (`DNFM_BUILD_APP=OFF`). Chạy test: `cmake -B build -S . && cmake --build build && ctest --test-dir build`.
1. Lệnh biên dịch trên Windows (Visual Studio / vcpkg):
   `cmake -B build -S . -DCMAKE_TOOLCHAIN_FILE="C:/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake"`
2. Lệnh biên dịch trên macOS:
   `cmake -B build -S . -G Xcode`
3. Tuyệt đối giới hạn AI:
   - Khi viết tính năng cho Windows, chỉ cho phép AI sửa file trong `src/platform/win32` và `src/ui/win32`.
   - Các file trong thư mục `core/` không được chứa `#include <windows.h>`.
