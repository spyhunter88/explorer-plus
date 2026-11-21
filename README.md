# ExplorerPlus

Trình quản lý file hai panel cho Windows, viết bằng C++20 (Core dùng chung) + Direct2D (UI Windows). Mục tiêu: nhanh, gọn, cảm giác như File Explorer của Windows 11 nhưng có hai panel, tab và các công cụ cho người dùng nhiều file.

Phiên bản hiện tại: **0.8.0** — xem [GUIDE/VERSION.md](GUIDE/VERSION.md) và [CHANGELOG.md](CHANGELOG.md).

## Tài liệu

Hướng dẫn nằm trong thư mục [GUIDE](GUIDE/README.md):

| Tài liệu | Nội dung |
|---|---|
| [GUIDE/FEATURES.md](GUIDE/FEATURES.md) | Tính năng và cách dùng |
| [GUIDE/DEVELOPMENT.md](GUIDE/DEVELOPMENT.md) | Phát triển, build, test, đóng gói và cài đặt trên Windows |
| [GUIDE/VERSION.md](GUIDE/VERSION.md) | Phiên bản hiện tại, quy tắc đánh số, cách nâng phiên bản |
| [GUIDE/compatibility/](GUIDE/compatibility/README.md) | Tương thích nền tảng, build trên macOS (Apple Silicon), hướng dẫn kiến trúc Dual-Native |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | Kiến trúc chi tiết (tầng, luồng, dữ liệu, UI Windows) |
| [CHANGELOG.md](CHANGELOG.md) | Lịch sử phiên bản |

## Bắt đầu nhanh

Dùng: tải `ExplorerPlus-<phiên bản>-win-x64.zip` (giải nén là chạy) hoặc `ExplorerPlus-<phiên bản>-setup.exe`. Yêu cầu Windows 10 1703+ / Windows 11 x64.

Build từ mã nguồn (Developer PowerShell for VS 2022):

```bash
cmake -B build -S . -G Ninja
cmake --build build
ctest --test-dir build
```

Chi tiết: [GUIDE/DEVELOPMENT.md](GUIDE/DEVELOPMENT.md).
