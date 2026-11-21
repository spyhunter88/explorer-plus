# Build trên macOS (Apple Silicon)

Trên macOS hiện chỉ build được Core (`dnfm_core`) và test của nó (`dnfm_core_tests`); chưa có tầng platform và UI cho macOS nên chưa có ứng dụng để chạy. Xem [README.md](README.md) trong thư mục này.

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

Lúc cấu hình, CMake in `macOS: chưa có src/platform/macos — chỉ build dnfm_core và dnfm_core_tests.` Đó là bình thường.

Kiểm tra file đã build đúng kiến trúc:

```bash
file build/dnfm_core_tests      # Mach-O 64-bit executable arm64
```

Chạy một nhóm test: `build/dnfm_core_tests Job_` (đối số là chuỗi lọc tên test).

### Tuỳ chọn

- `CMAKE_OSX_ARCHITECTURES=arm64` ghi rõ kiến trúc, nên vẫn ra arm64 kể cả khi CMake được cài bản Intel. Bản universal (arm64 + Intel): `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"`.
- `CMAKE_OSX_DEPLOYMENT_TARGET=13.0`: phiên bản macOS thấp nhất mà ứng dụng nhắm tới ([docs/ARCHITECTURE.md §1](../../docs/ARCHITECTURE.md)). Bỏ đi thì CMake dùng phiên bản macOS đang chạy.
- Dùng Xcode thay cho Ninja:

  ```bash
  cmake -B build-xcode -S . -G Xcode -DCMAKE_OSX_ARCHITECTURES=arm64
  cmake --build build-xcode --config Release
  ctest --test-dir build-xcode -C Release --output-on-failure
  ```

## Lỗi thường gặp

| Thông báo | Nguyên nhân / cách xử lý |
|---|---|
| `Chưa có UI macOS (src/ui/macos)…` | Đã bật `-DDNFM_BUILD_APP=ON`. Bỏ cờ đó (mặc định `OFF` trên macOS). |
| `DNFM_BUILD_APP=ON cần DNFM_BUILD_PLATFORM=ON` | Như trên. |
| `No SOURCES given to target: dnfm_platform` | Đã bật `-DDNFM_BUILD_PLATFORM=ON`, nhưng chưa có `src/platform/macos`. Bỏ cờ đó. |
| `src/core vi phạm quy tắc phụ thuộc` | Một file trong `src/core` include header của OS hoặc I/O trực tiếp. Chuyển phần đó sang `src/platform`. |
| File build ra là `x86_64` | CMake / terminal chạy dưới Rosetta. Xem phần kiểm tra `uname -m` ở trên, xoá thư mục `build` rồi cấu hình lại. |

Các script trong `tools/` (`package.ps1`, `make-app-icon.ps1`, bộ cài Inno Setup) chỉ dành cho Windows.
