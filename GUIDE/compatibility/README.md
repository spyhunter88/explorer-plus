# Tương thích nền tảng

ExplorerPlus tách thành Core (C++20 chuẩn, dùng chung) và hai tầng riêng cho từng hệ điều hành: platform (hệ thống file, theo dõi thư mục, icon, môi trường) và UI. Thiết kế: [Huong_Dan_Kien_Truc_Dual_Native.md](Huong_Dan_Kien_Truc_Dual_Native.md) và [docs/ARCHITECTURE.md](../../docs/ARCHITECTURE.md).

## Tình trạng (sau 0.8.0)

| Thành phần | Windows 10/11 x64 | macOS 13+ (Apple Silicon) | Linux |
|---|---|---|---|
| `dnfm_core` + `dnfm_core_tests` | Có, chạy test thường xuyên | Build được theo [MACOS.md](MACOS.md); chưa chạy trên máy Mac thật | Có (chỉ dùng để kiểm tra tính khả chuyển) |
| `dnfm_platform` (`src/platform/<os>`) + test tích hợp | Có | Đã viết (`src/platform/macos`, Objective-C++, `tests/platform/macos`); **chưa biên dịch trên Mac** | Không có kế hoạch |
| Ứng dụng (`src/ui/<os>`) | Có (`ExplorerPlus.exe`) | Đã viết (`src/ui/macos`, AppKit → `ExplorerPlus.app`); **chưa biên dịch, chưa chạy thử** | Không có kế hoạch |
| Đóng gói | `tools/package.ps1`, Inno Setup | `.app` ký ad-hoc; chưa có icon, `.dmg`, notarize | Không |

CMake mặc định bật `DNFM_BUILD_APP` và `DNFM_BUILD_PLATFORM` trên Windows và macOS, tắt trên OS khác.

Windows ARM64 chưa được build hay kiểm tra; gói phát hành chỉ có x64.

## Tính năng trên macOS

Giống bản Windows (cùng Core, cùng định dạng file cấu hình): một hoặc hai panel, nhiều tab mỗi panel (kéo tab sang panel kia, sang cửa sổ khác, hoặc ra ngoài thành cửa sổ mới), bốn kiểu xem, kiểu sắp xếp nhớ riêng từng thư mục, ô địa chỉ chia đoạn (chuột phải: thư mục con, copy / sửa địa chỉ), lịch sử Back / Forward (chuột phải), sidebar (Favorites, Pinned, Workspaces, Recent, cây ổ đĩa), panel xem trước, ô tìm kiếm của panel (theo tên, lọc theo loại, độ sâu), tìm theo tên và nội dung, copy / di chuyển / xoá chạy nền theo hàng đợi từng ổ với Pause / Cancel và hộp thoại trùng tên, cắt / dán (mục đang cắt vẽ mờ), kéo-thả với Finder, nén ZIP / giải nén, Eject ổ USB, Workspaces, menu chuột phải có bật / tắt từng lệnh, Cài đặt dùng chung mọi cửa sổ, gõ để nhảy, đóng cửa sổ khi còn thao tác thì chạy tiếp ở nền.

Phím tắt: F2, F5, ⇧F5, F6, F7, Backspace (lên cấp), Delete (Thùng rác), Tab / ← / → (đổi panel) như Windows; thêm phím của Finder: ⌘↑ / ⌘↓, ⌘[ / ⌘], ⌘⌫, ⇧⌘G, ⇧⌘., ⌥⌘V (di chuyển), ⌥⌘C (copy đường dẫn). ⌘1–⌘4 = Biểu tượng lớn / nhỏ / Danh sách / Chi tiết (thứ tự của Windows Ctrl+Shift+1–4). Danh sách đầy đủ nằm trong menu của app.

Khác vì hệ điều hành:

| Windows | macOS |
|---|---|
| This PC | *Computer* (thư mục ảo `mac:computer`: các volume) |
| Jump list trên taskbar | Menu của icon trên Dock, cùng nhóm: Pinned, Workspaces, Favorites, My Shortcuts |
| Win+E, "Open with ExplorerPlus", thay Explorer | Services › *Open in ExplorerPlus*, kéo thư mục lên icon Dock, `open -a ExplorerPlus <thư mục>`. macOS không cho thay Finder |
| Format… | *Erase…* mở Disk Utility |
| Overlay của Shell (OneDrive...) | Không có; thay bằng chấm màu tag Finder |
| Menu Explorer đầy đủ (*Show more options*) | Không có tương đương; menu gọn có *Open With*, *Share*, *Show in Finder* |
| Chế độ hộp thoại copy của Windows | Không có |

Chỉ có trên macOS:

- **Tag Finder**: mục *Tags* ở sidebar (7 tag màu + tag người dùng thêm, lưu ở `tags.txt`). Bấm một tag để xem mọi file mang tag đó (Spotlight, thư mục ảo `mac:tag:<tên>`); thả file lên một tag để gắn; chuột phải › *Tags ▸* để bật / tắt, *New Tag…*, *Remove All Tags*; cột *Tags* và chấm màu cạnh tên. Tag đọc / ghi đúng xattr Finder dùng, nên Finder thấy y như vậy.
- **Quick Look**: Space mở bảng Quick Look (phóng ra từ icon). Panel xem trước dùng `QLPreviewView`, xem được trang PDF, Office, video.
- **Spotlight** trong cửa sổ Tìm kiếm (nhanh, tìm cả chữ trong PDF / Office). Mục *Recent* cũng lấy từ Spotlight (file mở trong 30 ngày).
- **Share** (AirDrop, Mail, Messages...) trong menu chuột phải và toolbar.
- Biểu tượng proxy trên thanh tiêu đề (kéo thư mục đang mở sang app khác), badge số thao tác đang chạy trên icon Dock, nhận file "hứa hẹn" khi kéo từ Mail / Photos / trình duyệt.
- Bundle (`.app`, `.framework`, thư viện Photos...) hiện như file, như Finder; mở bằng Enter / nháy đúp.

## Kết quả kiểm tra tính khả chuyển của Core

Lần kiểm tra gần nhất (2026-11-21):

- **Build ngoài MSVC**: Core và test build bằng GCC 15.2 trên Linux x86_64 với `-Wall -Wextra -Wpedantic`, không còn cảnh báo; 128 test đều qua. Đây là cách gần nhất có được khi không có máy Mac: cùng đường build không phải MSVC của `CMakeLists.txt`, nhưng khác trình biên dịch (Apple clang) và thư viện chuẩn (libc++).
- **Đã sửa khi kiểm tra**:
  - Hai test khoá lane (`Job_CancelWhileWaitingForLaneLock`, `Job_RunNowBypassesLaneLock`) chỉ qua trên Windows: copy giả lập ngủ 3ms mỗi chunk, Windows làm tròn lên ~15,6ms còn Linux / macOS ngủ đúng 3ms, nên job xong trước khi test kịp kiểm tra. Test giờ dùng 15ms mỗi chunk.
  - Một hàm không dùng trong `JobQueue.cpp` gây cảnh báo `-Wunused-function` của GCC / clang (MSVC không báo).
- **Rà mã nguồn Core** cho những chỗ hay hỏng trên libc++ của Apple: không dùng `std::format`, `std::jthread` / `std::stop_token` (có `CancellationToken` riêng), `std::filesystem`, `std::to_chars` / `std::from_chars`, `<ranges>`, múi giờ của `<chrono>`, `std::expected` (có `Expected.h` riêng). Chuỗi trong Core là UTF-8 (`std::string`), không dùng `std::wstring` (UTF-16 trên Windows nhưng UTF-32 trên macOS).
- **Quy tắc phụ thuộc**: `cmake/CheckCoreIncludes.cmake` chạy mỗi lần build trên mọi OS, chặn header của Windows (`windows.h`, `shlobj.h`...), của macOS (`Foundation/`, `AppKit/`, `CoreServices/`...), POSIX (`unistd.h`, `sys/`) và I/O trực tiếp (`<filesystem>`, `<fstream>`, `<cstdio>`).

Chưa kiểm tra: build bằng Apple clang / libc++ trên máy Mac thật. Ai có máy Mac nên chạy [MACOS.md](MACOS.md) và ghi kết quả vào đây.

## Việc còn lại cho macOS

1. Build lần đầu trên Mac thật, sửa lỗi biên dịch, chạy `dnfm_platform_tests`.
2. Chạy thử bằng tay các tính năng ở trên (kéo-thả, tab giữa các cửa sổ, Quick Look, Eject, quyền truy cập thư mục).
3. Icon `.icns`, gói `.dmg`, ký Developer ID và notarize.
