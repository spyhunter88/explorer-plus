# Phát triển, build và cài đặt (Windows)

Build trên macOS: [compatibility/MACOS.md](compatibility/MACOS.md).

## Yêu cầu

- Windows 10/11 x64.
- Visual Studio 2022 (MSVC, C++20) với workload *Desktop development with C++*; bản Preview cũng được.
- CMake ≥ 3.21 và Ninja (có sẵn trong Visual Studio).
- Tuỳ chọn: Inno Setup 6 để tạo bộ cài (`winget install JRSoftware.InnoSetup`).

Mọi lệnh dưới đây chạy trong *Developer PowerShell / Command Prompt for VS 2022* (hoặc sau `vcvars64.bat`) để có `cl`, `cmake`, `ninja` trên PATH.

## Build và test

```bash
cmake -B build -S . -G Ninja
```

```bash
cmake --build build
```

```bash
ctest --test-dir build
```

Kết quả trong `build/`:

| Target | Nội dung |
|---|---|
| `dnfm_core` | Core C++20, không phụ thuộc OS |
| `dnfm_core_tests` | Test của Core (chạy được trên mọi OS) |
| `dnfm_platform` | Hiện thực Windows của các port (`src/platform/win32`) |
| `dnfm_platform_tests` | Test tích hợp trên hệ thống file thật |
| `ExplorerPlus.exe` | Ứng dụng |

Chạy một nhóm test: `build\dnfm_core_tests.exe <chuỗi lọc tên test>` (ví dụ `Job_`).

### Tuỳ chọn CMake

| Tuỳ chọn | Mặc định | Ý nghĩa |
|---|---|---|
| `DNFM_BUILD_APP` | `ON` trên Windows, `OFF` nơi khác | Build ứng dụng (cần `src/ui`) |
| `DNFM_BUILD_PLATFORM` | `ON` trên Windows, `OFF` nơi khác | Build tầng platform + test tích hợp |
| `DNFM_BUILD_TESTS` | `ON` | Build test |

`VCPKG_ROOT` được đặt thì toolchain vcpkg tự nạp (hiện chưa dùng gói nào).

## Quy tắc mã nguồn

- `src/core` chỉ dùng C++20 chuẩn: không include header hệ điều hành, `platform/`, `ui/`, cũng không tự đọc / ghi file. Mỗi lần build, `cmake/CheckCoreIncludes.cmake` kiểm tra và báo lỗi nếu vi phạm.
- Code riêng Windows nằm trong `src/platform/win32` và `src/ui/win32`.
- Kiến trúc chi tiết: [docs/ARCHITECTURE.md](../docs/ARCHITECTURE.md).

## Chạy bản dev

- Dữ liệu riêng cho bản dev: đặt biến môi trường `EXPLORERPLUS_DATA_DIR` trỏ tới một thư mục khác trước khi chạy, để không đụng `%APPDATA%\ExplorerPlus` của bản đang dùng hằng ngày.
- App đang chạy khoá `ExplorerPlus.exe`, nên link lại sẽ báo `LNK1168`. Đóng mọi cửa sổ ExplorerPlus chạy từ thư mục build rồi build lại.

## Đóng gói

```bash
powershell -ExecutionPolicy Bypass -File tools/package.ps1
```

Script build Release (thư mục `build-release`) rồi tạo trong `dist/`:

- `ExplorerPlus-<phiên bản>-win-x64.zip` — bản portable.
- `ExplorerPlus-<phiên bản>-setup.exe` — bộ cài, chỉ khi máy có Inno Setup 6. Bỏ qua bằng `-SkipInstaller`.

Exe link CRT tĩnh nên chỉ cần Windows 10 1703+ / Windows 11 x64, không cần VC++ Redistributable; script kiểm tra exe không phụ thuộc DLL của CRT. Phiên bản lấy từ `project(VERSION …)` trong `CMakeLists.txt` (xem [VERSION.md](VERSION.md)).

## Cài đặt và gỡ cài đặt

- **Portable**: giải nén zip vào thư mục bất kỳ rồi chạy `ExplorerPlus.exe`. Muốn dữ liệu đi theo thư mục app thay vì nằm ở `%APPDATA%`, đặt file `ExplorerPlus.datadir` cạnh exe: file trống = dữ liệu nằm ngay cạnh exe; hoặc ghi một đường dẫn ở dòng đầu (tuyệt đối, hoặc tương đối so với thư mục exe; dòng bắt đầu bằng `#` bị bỏ qua). Biến môi trường `EXPLORERPLUS_DATA_DIR` vẫn được ưu tiên hơn.
- **Bộ cài**: cài cho người dùng hiện tại (không cần quyền quản trị) vào `%LOCALAPPDATA%\Programs\ExplorerPlus`.
- **Gỡ cài đặt**: bộ gỡ chạy `ExplorerPlus.exe --unregister` (xoá menu chuột phải, "Replace default", Win+E, jump list), giữ lại dữ liệu ở `%APPDATA%\ExplorerPlus`. Với bản portable, chạy lệnh đó bằng tay trước khi xoá thư mục.

Dữ liệu người dùng: `%APPDATA%\ExplorerPlus\`, hoặc thư mục do `ExplorerPlus.datadir` chỉ ra (`session.txt`, `settings.txt`, `folders.txt`, `workspaces.txt`).
