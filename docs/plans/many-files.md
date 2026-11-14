# Phương án: copy / move / xoá vài chục nghìn file

> Trạng thái (2026-11-14): **P1, P2 đã làm** (xem §2.1). P3–P9 chưa làm. Hiệu ứng thanh tiến độ (dải sáng kiểu Windows 10) đã làm, xem cuối file.
> Đọc trước: [docs/ARCHITECTURE.md](../ARCHITECTURE.md) §9 (JobQueue, QĐ-5), `src/core/JobQueue.cpp`, `src/platform/win32/Win32FileSystem.cpp`.

## 1. Số đo hiện tại

Máy dev, SSD, Windows 11 build 26340, chế độ "hộp thoại riêng". Dữ liệu: 20.000 file 0,5–4 KB trong 40 thư mục (43 MB), và 1.000 file lẻ ở cùng một thư mục. Script đo: tạo dữ liệu bằng .NET, điều khiển app bằng phím (copy-dán, Shift+Del, Del).

| Thao tác | App hiện tại | Đối chiếu |
|---|---|---|
| Copy thư mục 20.000 file | **21,9 s** | robocopy `/MT:1` 22 s · robocopy `/MT:8` **10,5 s** |
| Xoá vĩnh viễn thư mục 20.000 file | **6,2 s**, tiến độ đứng ở "0 of 1 item" suốt | .NET `Directory.Delete` 4,3 s |
| Đưa 1.000 file lẻ vào Thùng rác | **62,7 s** (~63 ms/file) → 30.000 file ≈ **31 phút** | Explorer xử lý cả lô trong một `IFileOperation` |

Kết luận: copy ngang Explorer/robocopy một luồng, nhưng **Thùng rác với nhiều mục lẻ là nghẽn nghiêm trọng**, và xoá vĩnh viễn không có tiến độ.

## 2.1 Kết quả P1 + P2

| Thao tác | Trước | Sau | Ghi chú |
|---|---|---|---|
| Thùng rác, 5.000 file lẻ (trong app) | ~63 ms/file | **19 ms/file** (95,9 s) | thư mục đang mở trong app nên watcher liệt kê lại liên tục (P6) |
| `TrashMany` riêng, 2.000 file (test tuỳ chọn) | — | **14,7 ms/file** | |
| `SHFileOperation` của Windows, 2.000 file | — | 12 ms/file | mức sàn: chính Thùng rác chậm (mỗi mục một file `$I` + đổi tên) |
| Xoá vĩnh viễn thư mục 20.000 file | 6,2 s, "0 of 1 item" | **6,8 s**, "4873 of 20041 items" | có phần trăm, tạm dừng, huỷ, Bỏ qua từng file |

- Mục tiêu "30.000 file lẻ < 30 s" ở P1 **không đạt được bằng Thùng rác**: chính Windows mất ~12 ms/file trên máy này (30.000 file ≈ 6 phút). App đã về sát mức đó. Đưa **một thư mục** chứa 30.000 file vào Thùng rác vẫn nhanh (một lần đổi tên).
- Hướng tiếp: P6 (bớt liệt kê lại thư mục đang mở) để kéo 19 → ~15 ms/file; có thể gợi ý xoá vĩnh viễn khi chọn > vài nghìn mục lẻ.
- Huỷ giữa lô: dừng ngay ở mục kế tiếp (test `Win32Fs_TrashManyCancelOptIn`).
- Test: 6 test core mới (`Job_TrashManyItems`, `Job_TrashNoRecycleBin*`, `Job_TrashOtherErrorAsksPerItem`, `Job_DeleteCountsEveryItem`, `Job_DeleteSkippedFileKeepsItsFolders`); 2 test platform chỉ chạy khi đặt `DNFM_TEST_RECYCLE_BIN=<số file>` vì dùng Thùng rác thật.

## 2. Vấn đề và cách sửa (theo thứ tự ưu tiên)

### P1 — Thùng rác: gom lô thay vì mỗi mục một `IFileOperation` (nghiêm trọng)

**Nguyên nhân:** `JobQueue::RunTrashOrDelete` gọi `IFileSystem::Trash(path)` cho từng mục; mỗi lần `Win32FileSystem::Trash` tạo `IFileOperation`, gọi `PerformOperations` (~60 ms cố định).

**Sửa:**
- Thêm vào `IFileSystem`: `Result<void> TrashMany(std::span<const Path>, ITrashSink&, CancellationToken)`; `ITrashSink::OnItem(index, Result<void>)` báo từng mục xong / lỗi.
- Win32: một `IFileOperation` cho mỗi lô ~1.000 mục (`DeleteItems` với `IShellItemArray`), kèm `IFileOperationProgressSink`:
  - `PostDeleteItem(hrDelete)` → đếm `filesDone`, ghi lỗi từng mục;
  - `PreDeleteItem` trả `HRESULT_FROM_WIN32(ERROR_CANCELLED)` khi job bị huỷ → dừng trong vòng một mục;
  - tạm dừng: chặn trong `PreDeleteItem` (`WaitIfPaused`).
- Lọc trước (như hiện tại, nhưng một lượt): ổ không có Thùng rác, tên kết thúc bằng dấu cách/dấu chấm → gom thành **một** câu hỏi "N mục không vào được Thùng rác — xoá vĩnh viễn?" thay vì hỏi từng mục.
- Mục lỗi sau khi lô chạy xong mới hỏi Retry/Skip (qua `Decide`, có "áp dụng cho tất cả").
- **Mục tiêu:** 30.000 file lẻ < 30 s; huỷ có tác dụng < 0,5 s.

### P2 — Xoá vĩnh viễn: đếm trước, xoá từng file có tiến độ

**Nguyên nhân:** `RunTrashOrDelete` tính tiến độ theo mục cấp trên (`filesTotal = sources.size()`); `Delete` xoá đệ quy cả cây trong một lần gọi.

**Sửa:**
- Dùng lại `Scan` (đã có cho copy) để liệt kê → danh sách `WorkItem`; xoá theo thứ tự ngược (file trước, thư mục sau), mỗi file một `Attempt`.
- Được: phần trăm đúng, thời gian còn lại, huỷ/tạm dừng giữa chừng, lỗi từng file (file đang mở…) hỏi Retry/Skip thay vì hỏng cả cây.
- Tuỳ chọn: xoá song song 4 luồng trên SSD (giống P3) để về gần 4 s.

### P3 — Copy / move khác ổ nhiều file nhỏ: chạy song song

**Bằng chứng:** robocopy 8 luồng nhanh gấp ~2 lần một luồng trên cùng dữ liệu.

**Sửa (trong `ExecuteItems`):**
- Thư mục vẫn tạo tuần tự theo thứ tự quét (cha trước con).
- File < 1 MB đưa vào nhóm N worker (N = 4–8); file lớn vẫn chạy một-một (tránh tranh băng thông, phân mảnh).
- Chỉ bật song song khi nguồn và đích không phải ổ quay: `IOCTL_STORAGE_QUERY_PROPERTY` + `StorageDeviceSeekPenaltyProperty` (thêm vào `VolumeInfo`). Ổ mạng: bật 4 luồng (giảm độ trễ mỗi file).
- `Decide` (hỏi người dùng) khoá theo job: chỉ một hộp thoại tại một thời điểm; chính sách "áp dụng cho tất cả" dùng chung giữa các worker.
- Bộ đếm tiến độ đã là `atomic`; `completedBytes` chuyển sang `atomic`; `currentFile` báo file mới nhất.
- Move khác ổ: copy + xoá nguồn ngay trong worker.
- **Mục tiêu:** 20.000 file nhỏ ≤ 12 s trên máy dev.

### P4 — Báo lỗi cuối job

Hiện chỉ giữ `lastError`. Thêm danh sách mục lỗi (giữ tối đa 10.000) kèm lý do; thanh kết quả ở đáy cửa sổ có nút **"Xem N lỗi"** mở danh sách (sao chép được). Cần cho việc copy vài chục nghìn file mà vài chục file lỗi.

### P5 — Xung đột hàng loạt: một câu hỏi tổng

Khi quét, liệt kê luôn thư mục đích (một lần mỗi thư mục, không `Stat` từng file) để biết trước bao nhiêu mục trùng tên. Nếu > 1: hỏi một lần **"1.234 mục đã có ở đích: Thay thế tất cả / Bỏ qua tất cả / Giữ cả hai / Quyết định từng mục"** (mục cuối mở hộp thoại so sánh hiện tại). Tránh hàng nghìn hộp thoại khi người dùng quên tick "áp dụng cho tất cả".

### P6 — Watcher thư mục đích: debounce thích ứng

`VirtualFS` debounce 100 ms rồi liệt kê lại **toàn bộ** thư mục. Khi đang copy hàng chục nghìn file vào thư mục đang mở, việc liệt kê lại lặp liên tục (tốn CPU, tranh I/O với chính job). Sửa: nếu lần flush trước mất T ms hoặc sự kiện vẫn dồn tới, chờ `max(100 ms, 4T)`, tối đa 2 s; tràn bộ đệm → liệt kê lại một lần. Đo CPU trước/sau.

### P7 — Thời gian còn lại với nhiều file nhỏ

Ước lượng theo byte sai khi mỗi file chỉ vài KB (chi phí mở/đóng file chiếm phần lớn). Dùng mô hình `thời gian ≈ số file còn lại × chi phí mỗi file + byte còn lại / tốc độ byte`, ước lượng từ mẫu trượt (file, byte) trong ~5 s. Hiện thêm "N mục/giây" khi file trung bình nhỏ.

### P8 — Kéo-thả và clipboard với hàng chục nghìn mục

`StartFileDrag` gọi `SHParseDisplayName` cho từng mục rồi `SHCreateDataObject` → bắt đầu kéo chậm (cần đo với 30.000 mục). Trên ~2.000 mục: tự dựng `IDataObject` chỉ có `CF_HDROP` + `Preferred DropEffect` (Explorer nhận được). Clipboard đã dùng `CF_HDROP`.

### P9 — Quét song song với chạy, bộ nhớ

- Hiện quét xong toàn bộ rồi mới chạy. Với ổ mạng hoặc hàng triệu file, nên vừa quét vừa chạy (tổng số tăng dần, chỉ hiện thời gian còn lại khi quét xong).
- `WorkItem` giữ hai `Path` đầy đủ (~300 byte/mục): 1 triệu file ≈ 300 MB. Gọn lại: chỉ số thư mục cha + tên, đường dẫn đích suy ra từ đường dẫn tương đối.
- Ưu tiên thấp: dữ liệu vài chục nghìn file chưa cần.

## 3. Thứ tự làm và kiểm tra

1. P1 → P2 (sửa nghẽn và tiến độ xoá) — một PR.
2. P3 (song song) + P7 (thời gian còn lại).
3. P4, P5 (báo lỗi, xung đột hàng loạt).
4. P6, P8, P9 khi đo thấy cần.

Kiểm tra:
- Test core với `FakeFileSystem`: song song cho kết quả giống tuần tự; huỷ / tạm dừng giữa chừng; mỗi lúc chỉ một hộp thoại xung đột; "áp dụng cho tất cả" có hiệu lực cho mọi worker.
- Test platform: `TrashMany` 2.000 file (có mục lỗi giả lập: file đang mở), huỷ giữa lô.
- Script đo `tools/bench-many-files.ps1` (dựng lại từ script trong lượt này): bảng §1 trước/sau.

## 4. Đã làm: thanh tiến độ có dải sáng (kiểu Windows 10)

Thanh mặc định của Windows 11 phẳng, không có hiệu ứng, nên app tự vẽ (`src/ui/win32/AnimatedProgress.{h,cpp}`):
- dải sáng chạy dọc phần đã xong mỗi ~2,2 s, **kể cả khi phần trăm đứng yên**; dừng khi tạm dừng (vàng) / chờ trả lời (đỏ);
- phần trăm trượt mượt tới giá trị mới;
- chưa biết tổng (đang đếm, đang chờ lane): khối sáng chạy qua lại;
- vẽ GDI vào bitmap đệm, 60 hình/giây, nhận `PBM_SETPOS` (0..1000) / `PBM_SETSTATE` / `PBM_SETMARQUEE` như thanh chuẩn.
