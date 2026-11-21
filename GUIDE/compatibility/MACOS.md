# Build và chạy trên macOS (Apple Silicon)

Trên macOS, CMake build đủ: Core (`dnfm_core`), tầng platform (`src/platform/macos`), ứng dụng `ExplorerPlus.app` (`src/ui/macos`, AppKit) và hai bộ test. Mã macOS **chưa được biên dịch trên máy Mac thật** (viết trên Windows), nên lần build đầu có thể còn lỗi biên dịch nhỏ. Tình trạng và danh sách tính năng: [README.md](README.md) trong thư mục này.

## Yêu cầu

- Mac chip Apple (M1 trở lên), macOS 13 trở lên.
- Xcode 15+ hoặc chỉ Command Line Tools: `xcode-select --install`.
- CMake ≥ 3.21 và Ninja, ví dụ qua Homebrew: `brew install cmake ninja`.

Kiểm tra đang chạy native arm64, không qua Rosetta:

```bash
uname -m            # phải in arm64
which cmake         # Homebrew cho Apple Silicon nằm ở /opt/homebrew/bin
```

Nếu `uname -m` in `x86_64`, terminal đang chạy dưới Rosetta; tắt *Open using Rosetta* của Terminal / iTerm rồi mở lại.

## Build và chạy test

```bash
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0
```

```bash
cmake --build build
```

```bash
ctest --test-dir build --output-on-failure
```

Kết quả trong `build/`:

| Target | Nội dung |
|---|---|
| `dnfm_core_tests` | Test của Core |
| `dnfm_platform_tests` | Test tích hợp trên hệ thống file thật (`tests/platform/macos`): liệt kê, copy / move / rename, xoá không đi theo symlink, FSEvents, khoá lane, tag Finder, icon |
| `ExplorerPlus.app` | Ứng dụng, ký ad-hoc sau mỗi lần build |

Chạy một nhóm test: `build/dnfm_platform_tests MacWatcher_` (đối số là chuỗi lọc tên test).

## Chạy ứng dụng

```bash
open build/ExplorerPlus.app
```

Mở thẳng một thư mục: `open -a "$PWD/build/ExplorerPlus.app" ~/Downloads`. Xem log khi phát triển: chạy file thực thi trong bundle, `build/ExplorerPlus.app/Contents/MacOS/ExplorerPlus ~/Downloads`.

Dữ liệu người dùng nằm ở `~/Library/Application Support/ExplorerPlus/`: `session.txt`, `settings.txt`, `folders.txt`, `workspaces.txt` (cùng định dạng với bản Windows) và `tags.txt`. Bản dev dùng thư mục riêng: `EXPLORERPLUS_DATA_DIR=/tmp/ep-dev build/ExplorerPlus.app/Contents/MacOS/ExplorerPlus`.

Lần đầu mở Desktop / Documents / Downloads / ổ USB, macOS hỏi quyền cho ExplorerPlus. Các thư mục được bảo vệ khác (Mail, Safari...) cần *System Settings › Privacy & Security › Full Disk Access*. Bản ký ad-hoc có thể bị hỏi lại sau mỗi lần build.

### Tuỳ chọn

- `CMAKE_OSX_ARCHITECTURES=arm64` ghi rõ kiến trúc. Bản universal (arm64 + Intel): `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"`.
- `CMAKE_OSX_DEPLOYMENT_TARGET=13.0`: phiên bản macOS thấp nhất ([docs/ARCHITECTURE.md §1](../../docs/ARCHITECTURE.md)). Code dùng API của macOS 13 (`NSSharingServicePicker.standardShareMenuItem`).
- `DNFM_CODESIGN_IDENTITY`: mặc định `-` (ad-hoc). Phát hành: `-DDNFM_CODESIGN_IDENTITY="Developer ID Application: …"`; để rỗng thì không ký.
- `DNFM_BUNDLE_ID`: mặc định `com.explorerplus.ExplorerPlus`.
- Chỉ build Core + test như trước: `-DDNFM_BUILD_APP=OFF -DDNFM_BUILD_PLATFORM=OFF`.
- Dùng Xcode thay cho Ninja:
  ```bash
  cmake -B build-xcode -S . -G Xcode -DCMAKE_OSX_ARCHITECTURES=arm64
  cmake --build build-xcode --config Release
  ctest --test-dir build-xcode -C Release --output-on-failure
  ```

## Lỗi thường gặp

| Thông báo | Nguyên nhân / cách xử lý |
|---|---|
| `src/core vi phạm quy tắc phụ thuộc` | Một file trong `src/core` include header của OS hoặc I/O trực tiếp. Chuyển phần đó sang `src/platform`. |
| File build ra là `x86_64` | CMake / terminal chạy dưới Rosetta. Xem phần kiểm tra `uname -m` ở trên, xoá thư mục `build` rồi cấu hình lại. |
| `codesign … errSecInternalComponent` | Ký bằng chứng chỉ thật qua SSH khi keychain bị khoá. Dùng `-DDNFM_CODESIGN_IDENTITY=-` (ad-hoc, không cần keychain). |
| Thư mục hiện "Access denied (macOS privacy protection…)" | Quyền truy cập (TCC). Cho phép ExplorerPlus trong *Privacy & Security › Files and Folders* hoặc *Full Disk Access*. |
| Mục Tags / Recent rỗng | Spotlight tắt cho volume đó (`mdutil -s /`). |

Các script trong `tools/` (`package.ps1`, `make-app-icon.ps1`, bộ cài Inno Setup) chỉ dành cho Windows. Chưa có icon `.icns` và gói `.dmg`.
