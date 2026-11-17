# ExplorerPlus

Trình quản lý file hai panel cho Windows, viết bằng C++20 (Core dùng chung) + Direct2D (UI Windows). Mục tiêu: nhanh, gọn, cảm giác như File Explorer của Windows 11 nhưng có hai panel, tab và các công cụ cho người dùng nhiều file.

Phiên bản hiện tại: **0.8.0** — xem [CHANGELOG.md](CHANGELOG.md). Trước 0.8.0 ứng dụng tên là *Dual File Manager*; dữ liệu và tích hợp Windows của bản cũ được tự chuyển sang khi chạy ExplorerPlus lần đầu.

## Tính năng

**Duyệt file**
- Một hoặc hai panel (Ctrl+\\), mỗi panel nhiều tab; kéo tab sang panel kia, sang cửa sổ khác, hoặc thả ra ngoài để tách cửa sổ.
- Bốn kiểu xem: Chi tiết, Danh sách, Biểu tượng nhỏ, Biểu tượng lớn (thumbnail ảnh / video / PDF); cột Name / Type / Size / Date modified; kiểu sắp xếp nhớ riêng cho từng thư mục.
- Ô địa chỉ chia đoạn kiểu Explorer, lịch sử Back / Forward (chuột phải để nhảy thẳng), trang *This PC*.
- Panel xem trước (Alt+P): thumbnail lớn hoặc nội dung văn bản.
- Tìm kiếm theo tên và nội dung (Ctrl+F).

**Sidebar**
- *Quick access* (dùng chung với Explorer), *Pinned* (ghim riêng của app), *Workspaces*, *Recent* (lọc được trong Cài đặt), cây *This PC*.

**Workspaces**
- Lưu các tab đang mở thành một workspace có tên bằng nút 💾 trên thanh tab; cập nhật lại bất cứ lúc nào.
- Bấm workspace ở sidebar để mở lại toàn bộ tab; chuột phải để mở ở cửa sổ mới, đổi tên, ẩn, xoá.
- Cài đặt → *Workspaces*: bật/tắt tính năng, giới hạn số tab mỗi workspace, sắp xếp, bật/tắt, xoá từng workspace.

**Jump list trên taskbar**
- Chuột phải nút app trên taskbar để mở nhanh thư mục ghim, workspace, Quick access và danh sách *My shortcuts* riêng.
- Cài đặt → *Taskbar*: chọn nhóm nào hiện, quản lý *My shortcuts*; hoặc chuột phải một thư mục → *Add to taskbar jump list*.

**Thao tác file**
- Copy / di chuyển / xoá chạy nền theo hàng đợi từng ổ, có Pause / Cancel, hộp thoại trùng tên so sánh hai file; hoặc dùng hộp thoại của Windows.
- Kéo-thả với Explorer, Desktop và các nguồn giải nén khi thả (WinRAR, 7-Zip, đính kèm mail); clipboard dùng chung với Explorer (mục vừa cắt vẽ mờ), menu chuột phải gọn kiểu Windows 11 hoặc menu Explorer đầy đủ.

**Tích hợp Windows** (chỉ ghi HKCU, không cần quyền quản trị)
- Win+E mở ExplorerPlus, mục "Open with ExplorerPlus" trong menu chuột phải của Explorer, thay Explorer làm trình mở thư mục mặc định.

Phím tắt đầy đủ: [docs/ARCHITECTURE.md §11.1](docs/ARCHITECTURE.md#111-ui-windows-srcuiwin32).

## Build

Yêu cầu: Visual Studio 2022 (MSVC, C++20), CMake ≥ 3.21, Windows 10/11.

```bash
cmake -B build -S . -G Ninja
```

```bash
cmake --build build
```

```bash
ctest --test-dir build
```

Chạy trong *Developer PowerShell / Command Prompt for VS 2022* (hoặc sau `vcvars64.bat`). Trên OS khác chỉ build Core và test: `-DDNFM_BUILD_APP=OFF`.

## Đóng gói

```bash
powershell -ExecutionPolicy Bypass -File tools/package.ps1
```

Build Release (thư mục `build-release`) rồi tạo trong `dist/`:

- `ExplorerPlus-<phiên bản>-win-x64.zip` — bản portable: giải nén là chạy.
- `ExplorerPlus-<phiên bản>-setup.exe` — bộ cài, chỉ khi máy có Inno Setup 6 (`winget install JRSoftware.InnoSetup`). Cài cho người dùng hiện tại (không cần admin) vào `%LOCALAPPDATA%\Programs\ExplorerPlus`; gỡ cài đặt sẽ chạy `ExplorerPlus.exe --unregister` (xoá menu chuột phải, "Replace default", Win+E, jump list), giữ lại dữ liệu ở `%APPDATA%\ExplorerPlus`.

Exe link CRT tĩnh nên chỉ cần Windows 10 1703+ / Windows 11 x64, không cần VC++ Redistributable. Phiên bản lấy từ `project(VERSION …)` trong `CMakeLists.txt`.

## Tài liệu

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — kiến trúc chi tiết (tầng, luồng, dữ liệu, UI Windows, Workspaces và jump list §11.2).
- [Huong_Dan_Kien_Truc_Dual_Native.md](Huong_Dan_Kien_Truc_Dual_Native.md) — hướng dẫn cấu trúc thư mục và quy tắc cho AI.
- [CHANGELOG.md](CHANGELOG.md) — lịch sử phiên bản.

Dữ liệu người dùng: `%APPDATA%\ExplorerPlus\` (`session.txt`, `settings.txt`, `folders.txt`, `workspaces.txt`).
