# Ổ mạng, cloud, điện thoại: hiện ra và không làm đứng UI

## Bối cảnh

- Điện thoại nối qua Phone Link là một **sync root** của Cloud Files API, có đường dẫn thật:
  `%USERPROFILE%\CrossDevice\<tên máy>\storage\…` (reparse tag `IO_REPARSE_TAG_CLOUD_*`). OneDrive, Google Drive (chế độ
  Mirror), Dropbox, ownCloud cũng vậy. App thiếu khâu **phát hiện** chúng, không cần hệ thống file mới.
- Các thư mục đó nằm trên `C:`, nên trước đây chúng dùng chung hàng đợi I/O `C:/` (2 chỗ) với SSD.

## Quyết định

| # | Quyết định | Ở đâu |
|---|---|---|
| 1 | `IFileSystem::IoDomain(path)`: gốc ổ / share; sync root là vùng `cloud:<khoá gốc>`. Chỉ xử lý chuỗi + bảng trong bộ nhớ (đọc registry 30 giây một lần) | `IFileSystem.h`, `Win32FileSystem`, `win32::SyncRootKeyOf` |
| 2 | `VirtualFS` xếp hàng theo vùng, mỗi vùng 2 việc; luồng tạo thêm khi không còn luồng rảnh (trần 32); việc bị huỷ chạy ngay (trả `Cancelled`, không gọi OS) | `VirtualFS.cpp` |
| 3 | Sức khoẻ vùng: chạy quá 2 s → `Slow`; mọi chỗ bị chiếm quá 15 s → `Unresponsive`: `Load` trả `NetworkUnavailable` ngay. Tự khỏi khi các việc kẹt trả về | `VirtualFS::DomainStatus` |
| 4 | `TabManager::CancelLoad`: ở lại thư mục cũ, đổi generation để bỏ qua kết quả đến muộn (lời gọi OS không huỷ được vẫn có thể thành công) | `TabManager.cpp` |
| 5 | `BackgroundRunner` và `IconCache` xếp hàng theo vùng (mỗi vùng 1 việc, các vùng song song) | `ui/win32` |
| 6 | Hiển thị lúc chờ: dưới 250 ms không đổi gì; từ 250 ms có "⋯" và thanh chạy; từ 2 s có dòng báo, nút Cancel và Esc; lỗi có nút "Try again" | `MainWindowPaint.cpp` |
| 7 | Phát hiện: `IEnvironment::Locations()` (sync root, ổ mạng đã nhớ mà chưa gắn, network location). `Drives()` không chạm ổ mạng; dung lượng hỏi bằng `DriveSpace` trên vùng của ổ | `Win32Environment` |
| 8 | `EntryFlag_Offline` (placeholder): thumbnail `SIIGBF_INCACHEONLY`, xem trước và tìm theo nội dung bỏ qua, `ReadContent` → `NotSupported` | core + platform |
| 9 | Copy tới đích chậm (UNC, ổ mạng, sync root): ghi `<tên>.eptmp` rồi `MoveFileEx`. Nhật ký `staging/<pid>.txt`; `CleanupStaging` chỉ dọn nhật ký của tiến trình đã kết thúc và chỉ xoá file `.eptmp` | `Win32FileSystem::Copy` |
| 10 | Lane của JobQueue cho đích nằm trong sync root: `physicalId = "cloud:<gốc>"` | `Win32FileSystem::GetVolume` |

## Thoát app và lỗi giữa chừng

- Khi thoát, `ShutdownWatchdog` (3 giây) gọi `TerminateProcess` nếu còn luồng kẹt; OS thu hồi bộ nhớ và handle.
- Khi app chạy lâu: mỗi vùng giữ tối đa 2 luồng `VirtualFS` và 1 luồng runner / icon, nên số luồng kẹt có giới hạn. Kết quả đến muộn bị bỏ theo generation. Snapshot được giải phóng khi luồng kẹt trả về.
- File dở mang tên thật không bao giờ còn lại ở đích chậm. File tạm sót được dọn ở lần mở app sau.

## Chưa làm

- Provider `shell:` cho nguồn không có đường dẫn: MTP qua cáp, FTP, iPhone.
- Snapshot từng phần cho thư mục mạng rất lớn (§8.1).
- Tab nền khôi phục từ phiên vẫn liệt kê ngay khi mở app. Vì đã tách vùng, chúng chỉ chiếm vùng của mình.
- Lối tắt `.search-ms` của Phone Link (Camera, Downloads…) vẫn hiện như file `.lnk`.
- Trang This PC trong danh sách chính chưa hiện các vị trí mới; hiện chúng chỉ có trong cây sidebar.
- macOS: chưa liệt kê `~/Library/CloudStorage`.
