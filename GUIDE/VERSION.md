# Thông tin phiên bản

> English: [VERSION.en.md](VERSION.en.md). Nâng phiên bản thì sửa cả hai file.

| | |
|---|---|
| Phiên bản hiện tại | **0.10.4** (2026-12-03) |
| Tên ứng dụng | ExplorerPlus (trước 0.8.0: *Dual File Manager* / `DualNativeFileManager`) |
| Nền tảng phát hành | Windows 10 1703+ / Windows 11, x64 |
| Lịch sử thay đổi | [CHANGELOG.md](../CHANGELOG.md) |

## Quy tắc đánh số

- Theo [SemVer](https://semver.org/lang/vi/). Dòng 0.x còn đang phát triển: chưa hứa giữ tương thích định dạng file phiên (`session.txt`, `settings.txt`...).
- `CHANGELOG.md` theo [Keep a Changelog](https://keepachangelog.com/vi/1.1.0/): thay đổi chưa phát hành ghi ở mục *[Chưa phát hành]*.
- Các phiên bản trước 0.7.0 được đánh số lại theo lịch sử commit.

## Phiên bản được lấy từ đâu

`project(ExplorerPlus VERSION x.y.z)` trong `CMakeLists.txt` là nguồn duy nhất. Từ đó:

- `app.rc` ghi VERSIONINFO vào exe (Properties → Details; bộ cài / updater đọc để so phiên bản).
- `tools/package.ps1` đặt tên gói `ExplorerPlus-x.y.z-win-x64.zip` / `-setup.exe`.
- `cmake/BuildInfo.cmake` sinh `BuildInfo.h` (thư mục build) ở mỗi lần build: phiên bản, **ngày build** và **commit hash** — Cài đặt → *About* hiện ba thông tin này, kèm nút *Copy details*. Hash lấy bằng `git rev-parse --short=10 HEAD`, thêm `-dirty` nếu còn thay đổi chưa commit; không có git / không phải repo thì là `unknown`.

## Nâng phiên bản

1. Sửa số trong `project(… VERSION …)` của `CMakeLists.txt`.
2. Trong `CHANGELOG.md`, đổi mục *[Chưa phát hành]* thành `## [x.y.z] — YYYY-MM-DD` và mở một mục *[Chưa phát hành]* mới ở trên.
3. Sửa bảng ở đầu trang này và của [VERSION.en.md](VERSION.en.md), cùng dòng phiên bản trong `README.md`.
4. Chạy `tools/package.ps1` để tạo gói.

## Chuyển từ bản cũ (trước 0.8.0)

Lần đầu chạy, ExplorerPlus tự copy `session.txt`, `workspaces.txt` từ `%APPDATA%\DualNativeFileManager` (nếu chưa có thư mục mới), gỡ các tích hợp Windows đăng ký dưới tên cũ rồi bật lại đúng các tuỳ chọn đó với tên mới. Thư mục dữ liệu cũ được giữ nguyên.
