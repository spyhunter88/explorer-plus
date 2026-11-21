# Tương thích nền tảng

ExplorerPlus tách thành Core (C++20 chuẩn, dùng chung) và hai tầng riêng cho từng hệ điều hành: platform (hệ thống file, theo dõi thư mục, icon, môi trường) và UI. Thiết kế: [Huong_Dan_Kien_Truc_Dual_Native.md](Huong_Dan_Kien_Truc_Dual_Native.md) và [docs/ARCHITECTURE.md](../../docs/ARCHITECTURE.md).

## Tình trạng (sau 0.8.0)

| Thành phần | Windows 10/11 x64 | macOS 13+ (Apple Silicon) | Linux |
|---|---|---|---|
| `dnfm_core` + `dnfm_core_tests` | Có, chạy test thường xuyên | Build được theo [MACOS.md](MACOS.md); chưa chạy trên máy Mac thật | Có (chỉ dùng để kiểm tra tính khả chuyển) |
| `dnfm_platform` (`src/platform/<os>`) | Có | **Chưa có** `src/platform/macos` | Không có kế hoạch |
| Ứng dụng (`src/ui/<os>`) | Có (`ExplorerPlus.exe`) | **Chưa có** `src/ui/macos` | Không có kế hoạch |
| Đóng gói (`tools/package.ps1`, Inno Setup) | Có | Không | Không |

Tóm lại: trên macOS hiện chỉ build và chạy được Core cùng test của nó, chưa có ứng dụng để chạy. CMake tự chọn đúng phần này (`DNFM_BUILD_APP` và `DNFM_BUILD_PLATFORM` mặc định `OFF` ngoài Windows).

Windows ARM64 chưa được build hay kiểm tra; gói phát hành chỉ có x64.

## Kết quả kiểm tra tính khả chuyển của Core

Lần kiểm tra gần nhất (2026-11-21):

- **Build ngoài MSVC**: Core và test build bằng GCC 15.2 trên Linux x86_64 với `-Wall -Wextra -Wpedantic`, không còn cảnh báo; 128 test đều qua. Đây là cách gần nhất có được khi không có máy Mac: cùng đường build không phải MSVC của `CMakeLists.txt`, nhưng khác trình biên dịch (Apple clang) và thư viện chuẩn (libc++).
- **Đã sửa khi kiểm tra**:
  - Hai test khoá lane (`Job_CancelWhileWaitingForLaneLock`, `Job_RunNowBypassesLaneLock`) chỉ qua trên Windows: copy giả lập ngủ 3ms mỗi chunk, Windows làm tròn lên ~15,6ms còn Linux / macOS ngủ đúng 3ms, nên job xong trước khi test kịp kiểm tra. Test giờ dùng 15ms mỗi chunk.
  - Một hàm không dùng trong `JobQueue.cpp` gây cảnh báo `-Wunused-function` của GCC / clang (MSVC không báo).
- **Rà mã nguồn Core** cho những chỗ hay hỏng trên libc++ của Apple: không dùng `std::format`, `std::jthread` / `std::stop_token` (có `CancellationToken` riêng), `std::filesystem`, `std::to_chars` / `std::from_chars`, `<ranges>`, múi giờ của `<chrono>`, `std::expected` (có `Expected.h` riêng). Chuỗi trong Core là UTF-8 (`std::string`), không dùng `std::wstring` (UTF-16 trên Windows nhưng UTF-32 trên macOS).
- **Quy tắc phụ thuộc**: `cmake/CheckCoreIncludes.cmake` chạy mỗi lần build trên mọi OS, chặn header của Windows (`windows.h`, `shlobj.h`...), của macOS (`Foundation/`, `AppKit/`, `CoreServices/`...), POSIX (`unistd.h`, `sys/`) và I/O trực tiếp (`<filesystem>`, `<fstream>`, `<cstdio>`).

Chưa kiểm tra: build bằng Apple clang / libc++ trên máy Mac thật. Ai có máy Mac nên chạy [MACOS.md](MACOS.md) và ghi kết quả vào đây.

## Việc cần làm để có ứng dụng macOS

1. `src/platform/macos` (Objective-C++): hiện thực các port trong `src/core/ports/` — `IFileSystem`, `IDirectoryWatcher` (FSEvents), `IIconProvider` (QuickLookThumbnailing / NSWorkspace), `IEnvironment`, `ILaneLock`. Thêm file vào nhánh `elseif(APPLE)` của mục *3. PLATFORM* trong `CMakeLists.txt` (đã sẵn phần link framework và `-fobjc-arc`).
2. Test tích hợp `tests/platform/macos`, tương tự `tests/platform/win32`.
3. `src/ui/macos` (AppKit, Metal / CoreText) và danh sách `UI_SOURCES` cho APPLE; CMake đã có sẵn khung `MACOSX_BUNDLE`.
4. Đóng gói `.app` / `.dmg`, ký và notarize.
