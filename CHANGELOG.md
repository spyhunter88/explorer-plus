# Lịch sử phiên bản

Định dạng theo [Keep a Changelog](https://keepachangelog.com/vi/1.1.0/); số phiên bản theo [SemVer](https://semver.org/lang/vi/) (0.x: còn đang phát triển, chưa hứa giữ tương thích file phiên).
Các phiên bản trước 0.7.0 được đánh số lại theo lịch sử commit.

## [0.7.0] — 2026-11-16

### Thêm
- **Workspaces** — lưu bộ tab đang mở (cả hai panel) thành một workspace đặt tên, mở lại bằng một cú bấm.
  - Nút 💾 trên thanh tab: lưu thành workspace mới hoặc cập nhật workspace có sẵn (✓ = workspace đang mở trong cửa sổ).
  - Mục *Workspaces* ở sidebar (giữa *Pinned* và *Recent*): bấm để mở các tab vào cửa sổ hiện tại; chuột giữa hoặc chuột phải → *Open in new window*; chuột phải còn có Update, Rename, Hide, Delete.
  - Cài đặt → thẻ *Workspaces*: bật/tắt tính năng, số tab tối đa mỗi workspace (1–50, mặc định 20), sắp xếp lại, bật/tắt, xoá từng workspace.
  - Lưu ở `workspaces.txt` riêng, dùng chung cho mọi cửa sổ; đổi ở cửa sổ này thì cửa sổ khác cập nhật ngay.
  - Tham số dòng lệnh `--workspace=<id>`.
- **Jump list của taskbar** (chuột phải nút app trên taskbar).
  - Cài đặt → thẻ *Taskbar*: chọn nhóm hiện trong jump list — Pinned, Workspaces, Quick access, My shortcuts (danh sách riêng: thêm thư mục, bỏ, sắp xếp).
  - Chuột phải một thư mục (danh sách, sidebar, nền thư mục) → *Add to taskbar jump list* / *Remove from taskbar jump list*.
  - Tác vụ *New window*.

### Đổi
- Hộp thoại Cài đặt có thêm hai thẻ (Workspaces, Taskbar).

## [0.6.0] — 2026-11-16

### Thêm
- Tìm kiếm file theo tên / nội dung (Ctrl+F, F3): chạy nền, giới hạn độ sâu, nhiều mẫu tên, UTF-8 / UTF-16, kết quả theo lô.
- Tooltip đường dẫn đầy đủ ở sidebar.
- Recent: chỉ hiện file / chỉ hiện thư mục, số mục (1–20).

## [0.5.0] — 2026-11-15

### Thêm
- Cây *This PC* ở sidebar thay cho mục "Devices and drives".
- Kéo-thả tab giữa hai panel và giữa các cửa sổ; thả ra ngoài để tách cửa sổ mới; menu chuột phải của tab.

### Đổi
- Cài đặt chia thẻ: General, Windows integration, View, Recent.

## [0.4.0] — 2026-11-14

### Thêm
- Trang *This PC* (ô ổ đĩa có thanh dung lượng), cột *Type*.
- Menu chuột phải gọn kiểu Windows 11 (kèm "Show more options").
- "Replace default": mở thư mục / ổ đĩa bằng Dual File Manager.

## [0.3.0] — 2026-11-14

### Thêm
- Win+E mở app; mỗi lần mở là một instance riêng; giữ chuột khi kéo-thả để mở tab / thư mục.
- Hộp thoại tiến độ (Pause, Cancel, chạy nền khi đóng cửa sổ); tuỳ chọn dùng hộp thoại thao tác file của Windows.
- Thùng rác gộp lô, xoá vĩnh viễn có tiến độ từng mục.

## [0.2.0] — 2026-11-13

### Thêm
- Kéo-thả với Explorer, ô địa chỉ chia đoạn, màn Cài đặt, các thao tác file chuẩn; giao diện tiếng Anh.

## [0.1.0] — 2026-11-13

### Thêm
- Phiên bản đầu: Core C++20 (VirtualFS, TabManager, JobQueue), tầng platform Win32, UI Direct2D hai panel.
