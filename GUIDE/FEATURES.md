# Tính năng và cách dùng

ExplorerPlus là trình quản lý file hai panel cho Windows 10/11. Phần lớn thao tác giống File Explorer; trang này liệt kê những gì app có và cách dùng.

Phím tắt đầy đủ: [docs/ARCHITECTURE.md §11.1](../docs/ARCHITECTURE.md#111-ui-windows-srcuiwin32).

## Duyệt file

- Một hoặc hai panel (Ctrl+\\), mỗi panel nhiều tab; kéo tab sang panel kia, sang cửa sổ khác, hoặc thả ra ngoài để tách cửa sổ.
- Thanh tab thiếu chỗ: nút ‹ ở đầu và › ở cuối dời các tab đang hiện sang trái / phải một tab mỗi lần bấm, cuộn được cả khi tab đang mở bị khuất (mũi tên phía tab đang mở có màu nhấn). Nút "N ⌄" liệt kê mọi tab.
- Bốn kiểu xem: Chi tiết, Danh sách, Biểu tượng nhỏ, Biểu tượng lớn (thumbnail ảnh / video / PDF); cột Name / Type / Size / Date modified; kiểu sắp xếp nhớ riêng cho từng thư mục.
- Ô địa chỉ chia đoạn kiểu Explorer, lịch sử Back / Forward (chuột phải để nhảy thẳng), trang *This PC*.
- Panel xem trước (Alt+P): thumbnail lớn hoặc nội dung văn bản. Video và GIF / WebP động có nút ▶ để phát ngay trong panel (tạm dừng, tua, tắt tiếng).
- Ô tìm kiếm của panel (cạnh ô địa chỉ): gõ là kết quả thay cho danh sách thư mục, gồm file / thư mục chứa mọi từ đã gõ, không phân biệt hoa thường và dấu (`bao cao` khớp `Báo cáo`; chữ Hàn, Nhật, Trung so đúng chữ). Tìm trong thư mục hiện tại và 3 cấp thư mục con (đổi được: chỉ thư mục này … mọi cấp, nhớ cho lần sau), không đi vào shortcut / junction / symlink. Lọc theo loại: tất cả, thư mục, hoặc một đuôi file (kèm số mục mỗi loại). ↑ ↓ chọn, Enter mở, Ctrl+Enter mở thư mục chứa, Esc / bấm × quay về thư mục; Delete, Ctrl+C / Ctrl+X, Shift+F5 / F6 và kéo-thả áp dụng cho kết quả đang chọn.
- Tìm nhanh (Ctrl+F): khung kiểu Spotlight, liệt kê file hay dùng nhất và mục Gần đây; gõ để lọc chúng theo tên (không phân biệt dấu). Enter mở, Ctrl+Enter mở thư mục chứa, Shift+Del bỏ khỏi danh sách.
- Tìm kiếm đầy đủ theo tên và nội dung (F3 / Ctrl+E).

## Sidebar

*Quick access* (dùng chung với Explorer), *Pinned* (ghim riêng của app), *Workspaces*, *Recent* (lọc được trong Cài đặt), cây *This PC*.

## Ổ đĩa USB

Chuột phải một ổ USB (USB flash, ổ cứng / SSD gắn ngoài, đầu đọc thẻ USB) ở sidebar hoặc trong *This PC*, menu gọn có thêm:

- **Eject**: gỡ thiết bị an toàn, như *Safely Remove Hardware*. Tab đang mở trong ổ được chuyển về *This PC* trước để app không giữ ổ lại. Nếu chương trình khác (hoặc một cửa sổ ExplorerPlus khác) còn dùng ổ, app báo lỗi; đóng file / cửa sổ đó rồi thử lại.
- **Format…**: mở hộp thoại Format của Windows, giống mục Format trong menu Explorer. Windows tự xin quyền quản trị nếu ổ cần (ổ cứng USB).

Ổ hệ thống không bao giờ có hai mục này. Ổ CD và thẻ nhớ trong đầu đọc gắn sẵn vẫn có *Eject* như trước (đẩy khay / tháo đĩa). Menu Explorer đầy đủ (*Show more options*, Shift+F10) vẫn có các lệnh gốc của Windows.

## Workspaces

- Lưu các tab đang mở thành một workspace có tên bằng nút 💾 trên thanh tab; cập nhật lại bất cứ lúc nào.
- Bấm workspace ở sidebar để mở lại toàn bộ tab; chuột phải để mở ở cửa sổ mới, đổi tên, ẩn, xoá.
- Cài đặt → *Workspaces*: bật/tắt tính năng, giới hạn số tab mỗi workspace, sắp xếp, bật/tắt, xoá từng workspace.

## Jump list trên taskbar

- Chuột phải nút app trên taskbar để mở nhanh thư mục ghim, workspace, Quick access và danh sách *My shortcuts* riêng.
- Cài đặt → *Taskbar*: chọn nhóm nào hiện, quản lý *My shortcuts*; hoặc chuột phải một thư mục → *Add to taskbar jump list*.

## Thao tác file

- Copy / di chuyển / xoá chạy nền theo hàng đợi từng ổ, có Pause / Cancel, hộp thoại trùng tên so sánh hai file; hoặc dùng hộp thoại của Windows.
- Ctrl+Z hoàn tác di chuyển, đổi tên và xoá vào Thùng rác (khôi phục về chỗ cũ), tối đa 32 bước gần nhất như File Explorer; nhiều mục thì có hộp thoại tiến độ, trùng tên thì hỏi. Copy và xoá vĩnh viễn không hoàn tác được.
- Trong hộp thoại tiến độ, tên thư mục nguồn / đích có màu liên kết: bấm để mở ở tab mới, chuột phải để *Open folder* hoặc *Copy path*.
- Kéo-thả với Explorer, Desktop và các nguồn giải nén khi thả (WinRAR, 7-Zip, đính kèm mail); clipboard dùng chung với Explorer (mục vừa cắt vẽ mờ).
- Menu chuột phải gọn kiểu Windows 11 hoặc menu Explorer đầy đủ; nén thành ZIP, giải nén (*Extract*).

## Tích hợp Windows

Chỉ ghi HKCU, không cần quyền quản trị: Win+E mở ExplorerPlus, mục "Open with ExplorerPlus" trong menu chuột phải của Explorer, thay Explorer làm trình mở thư mục mặc định. Bật / tắt trong Cài đặt.

*Show in folder* của trình duyệt (danh sách tải về của Chrome / Edge, Firefox) và các app khác mở thư mục trong ExplorerPlus rồi chọn sẵn đúng file, như Explorer (cần bật "Replace default").

Mở một thư mục từ ngoài app (desktop, Explorer, app khác, jump list) khi đã có cửa sổ ExplorerPlus: thư mục mở thành tab mới trong cửa sổ dùng gần nhất. Chỉ khi chưa có cửa sổ nào mới mở cửa sổ mới (kèm các tab của phiên trước). Win+E cũng vậy: thêm tab *This PC* vào cửa sổ dùng gần nhất. Mở app từ Start / taskbar vẫn mở cửa sổ mới.

## Phiên bản đang chạy

Cài đặt → *About*: phiên bản, ngày build, commit hash của đúng bản exe đang chạy; *Copy details* copy cả ba dòng để dán vào báo lỗi.

## Dữ liệu người dùng

`%APPDATA%\ExplorerPlus\`: `session.txt` (tab, cửa sổ), `settings.txt`, `folders.txt` (kiểu sắp xếp từng thư mục), `usage.txt` (file đã mở, cho Tìm nhanh), `workspaces.txt`. Gỡ cài đặt không xoá thư mục này.
