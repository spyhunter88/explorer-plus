# Phương án: sửa các issue kiến trúc (rà soát 2026-11-16)

> Trạng thái (2026-11-16): đã làm hết trừ A12 mục 4–5 (CI, lưu trữ tài liệu cũ — chờ chủ dự án) — xem cột Trạng thái ở §1. Ban đầu: Mọi nhận định dưới đây rút ra từ việc đọc code ở commit `70f2f74`; chưa issue nào được tái hiện bằng test hay chạy app. Việc đầu tiên của mỗi mục là viết test tái hiện.
> Đọc trước: [docs/ARCHITECTURE.md](../ARCHITECTURE.md) §3, §4, §8, §9, §12; `src/core/JobQueue.cpp`, `src/core/VirtualFS.cpp`, `src/ui/win32/MainWindow.h`.

## 0. Quy ước cho người hiện thực

- **Mỗi mục A1…A12 là một commit (hoặc một PR) riêng**, làm theo thứ tự ở §1. Không gộp, không tiện tay refactor ngoài phạm vi mục đang làm.
- Viết test tái hiện **trước**, xác nhận nó đỏ, rồi mới sửa.
- Giữ quy tắc phụ thuộc: `src/core` chỉ dùng STL, không gọi API hệ điều hành, không dùng `<filesystem>` / `<fstream>` (I/O đi qua port). Target `dnfm_check_core_includes` phải vẫn xanh.
- Giữ QĐ-2: trạng thái Core chỉ được chạm trên UI thread; luồng nền trả dữ liệu bất biến qua `IAppHost::PostToUI`.
- Comment và thông điệp commit viết tiếng Việt, theo giọng các commit sẵn có. Tên test theo tiền tố nhóm (`Job_`, `Tabs_`, `Vfs_`, `Win32Fs_`…), dùng `TEST` / `CHECK` / `REQUIRE` của [TestHarness.h](../../tests/common/TestHarness.h).
- File nguồn mới phải thêm vào `CORE_HEADERS` / `CORE_SOURCES` / `UI_SOURCES` và danh sách test trong [CMakeLists.txt](../../CMakeLists.txt).
- Kiểm tra sau mỗi mục (lệnh cấu hình cụ thể xem README):

  ```bash
  cmake --build build --config Debug
  ```

  ```bash
  ctest --test-dir build -C Debug --output-on-failure
  ```

  Chạy riêng một nhóm: `dnfm_core_tests Job_`.
- Khi xong một mục: cập nhật dòng trạng thái ở bảng §1 và phần tương ứng trong `docs/ARCHITECTURE.md` (mục A12 liệt kê những chỗ đang lệch).
- Phần UI không có test tự động. Với thay đổi ở `src/ui/win32`, ghi rõ trong mô tả commit là đã chạy thử bằng tay những gì và chưa thử những gì.

## 1. Thứ tự và trạng thái

| Thứ tự | Mục | Mức | Phạm vi | Trạng thái |
|---|---|---|---|---|
| 1 | A1 — Copy/Move không đi xuyên junction / symlink | Nghiêm trọng (mất dữ liệu) | core + platform | xong |
| 2 | A9 — So sánh đường dẫn theo quy tắc của hệ thống file | Trung bình | core + platform | xong (bước 6 — gộp `SamePathCI` của UI — cố ý để lại: UI đã so không phân biệt hoa thường, đổi không lợi gì thêm) |
| 3 | A4 — Tách cài đặt và dữ liệu dùng chung khỏi `session.txt` | Nghiêm trọng (mất cài đặt) | ui | xong (chưa có test tự động — phần parse sẽ về Core ở A2 bước 3) |
| 4 | A6 — Đóng app không treo | Trung bình | ui | xong |
| 5 | A5 — Worker của VirtualFS không chặn nhau giữa các ổ | Trung bình | core | xong (luồng I/O rảnh chưa tự thoát — tối đa 8) |
| 6 | A7 — Debounce watcher thích ứng | Trung bình | core | xong (kèm: không liệt kê lại song song một thư mục) |
| 7 | A10 — Bỏ I/O đồng bộ trên UI thread | Trung bình | ui | xong (chưa thử tay kéo vào "Đã ghim") |
| 8 | A11 — Luồng tìm kiếm có chủ | Nhẹ | ui | xong |
| 9 | A3 — Lane theo ổ vật lý dùng chung giữa các cửa sổ | Nghiêm trọng (trái QĐ-5) | core + platform | xong (chưa thử tay hai cửa sổ) |
| 10 | A8 — JobQueue: bớt bộ nhớ khi quét, thu hồi luồng | Trung bình | core | xong (chưa đo bộ nhớ 500k file) |
| 11 | A2 — Kéo logic nghiệp vụ từ `MainWindow` về Core | Nghiêm trọng (dài hạn) | core + ui | xong (bước 3: đọc/ghi file cấu hình vẫn ở UI, chưa thêm IEnvironment::ReadUserFile — Core đã không phụ thuộc file) |
| 12 | A12 — Tài liệu, CMake, CI | Nhẹ | docs + build | xong 1–3; CI và lưu trữ tài liệu cũ chờ chủ dự án quyết |

A1 đứng đầu vì chạm tới dữ liệu người dùng. A9 đi ngay sau vì A1 và A3 dùng lại hàm so sánh đường dẫn. A2 để gần cuối vì lớn nhất và không chặn mục nào khác; nó chia thành nhiều bước nhỏ làm được xen kẽ.

---

## A1 — Copy/Move không đi xuyên junction / symlink

**Vấn đề.** `JobQueue::Scan` ([JobQueue.cpp:482-495](../../src/core/JobQueue.cpp)) coi mọi mục có `IsDirectory()` là thư mục thật và duyệt vào trong, không xét `EntryFlag_Symlink`. `RunDelete` thì có xét. Hệ quả:

- Move khác volume: nội dung phía sau junction được copy sang đích, rồi `ExecuteItems` xoá từng file nguồn **qua đường dẫn của junction** → xoá dữ liệu thật ở nơi junction trỏ tới.
- Junction trỏ vòng về tổ tiên: `Scan` không dừng, `items` phình tới hết bộ nhớ.
- Symlink file: `Win32FileSystem::Copy` gọi `CopyFileExW` không có `COPY_FILE_COPY_SYMLINK` → copy nội dung đích thay vì liên kết.

**Quyết định thiết kế.** Liên kết (symlink, junction) luôn là **một mục lá**: không bao giờ duyệt vào trong; copy = tạo lại liên kết ở đích; move = tạo lại liên kết rồi xoá liên kết nguồn (không đụng tới đích của nó). Giống hành vi của Explorer.

**Thay đổi.**

1. `src/core/ports/IFileSystem.h` — thêm phương thức có hiện thực mặc định:

   ```cpp
   // Tạo lại liên kết `src` (symlink file, symlink thư mục, junction) tại `dst`, không copy nội dung đích.
   // Đích tồn tại → AlreadyExists (không ghi đè). Mặc định: NotSupported.
   virtual Result<void> CopyLink(const Path& src, const Path& dst) { (void)dst; return MakeFsError(FsErrorCode::NotSupported, src); }
   ```

2. `src/core/JobQueue.cpp`
   - `WorkItem`: thêm `bool isLink = false;`.
   - `Scan`: mục gốc (từ `fs_.Stat`) hoặc mục con (từ `Enumerate`) có `EntryFlag_Symlink` → đẩy `WorkItem{…, isDirectory=false, isLink=true, size=0}`, tăng `filesTotal`, **không** đưa vào `stack`.
   - `ExecuteItems`: với `item.isLink`, phép thử trong `Attempt` là `fs_.CopyLink(item.source, t)`. `isNameConflictPossible = true`, nhưng `Overwrite` không áp dụng cho liên kết: nếu người dùng chọn Overwrite thì xoá đích bằng `fs_.Delete` rồi thử lại `CopyLink`. Lỗi `NotSupported` / `AccessDenied` đi qua `Decide` như lỗi thường (Thử lại / Bỏ qua / Huỷ).
   - Move khác volume: sau `CopyLink` thành công, `fs_.Delete(item.source)` như file thường. `Win32FileSystem::Delete` đã chỉ gỡ liên kết ([Win32FileSystem.cpp:128](../../src/platform/win32/Win32FileSystem.cpp)); giữ nguyên hành vi đó và thêm test khẳng định.
   - Nhánh "move cùng volume" (rename) không cần đổi: rename tác động lên chính liên kết.
   - Cập nhật mục "Chưa có" ở ARCHITECTURE.md §9.1 (bỏ dòng "xử lý symlink").

3. `src/platform/win32/Win32FileSystem.cpp` / `.h` — hiện thực `CopyLink`:
   - Symlink file: `CopyFileExW(…, COPY_FILE_COPY_SYMLINK | COPY_FILE_FAIL_IF_EXISTS)`.
   - Symlink thư mục và junction: mở nguồn với `FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS`, đọc bằng `FSCTL_GET_REPARSE_POINT`; `CreateDirectoryW(dst)`; mở đích cùng cờ với `GENERIC_WRITE`, ghi bằng `FSCTL_SET_REPARSE_POINT` đúng bộ đệm vừa đọc. Ghi lỗi → `RemoveDirectoryW(dst)` rồi trả lỗi.
   - Tạo symlink cần quyền (`ERROR_PRIVILEGE_NOT_HELD` khi không bật Developer Mode) → ánh xạ sang `AccessDenied`; junction không cần quyền.
   - `Copy` (file thường) giữ nguyên.

4. **Thu hẹp nghĩa của `EntryFlag_Symlink`** — `FlagsFromAttributes` ([Win32Util.cpp:134](../../src/platform/win32/Win32Util.cpp)) hiện gắn cờ cho **mọi** reparse point. Reparse point không phải liên kết (file đám mây, dedup, WIM…) sẽ bị A1 coi là mục lá và không được duyệt vào. Sửa: chỉ gắn `EntryFlag_Symlink` khi tag là liên kết tên (`IsReparseTagNameSurrogate(tag)`: `IO_REPARSE_TAG_SYMLINK`, `IO_REPARSE_TAG_MOUNT_POINT`).
   - Trong `Enumerate`: tag nằm ở `WIN32_FIND_DATAW::dwReserved0` khi có `FILE_ATTRIBUTE_REPARSE_POINT`. Đổi chữ ký thành `FlagsFromAttributes(DWORD attrs, DWORD reparseTag = 0)`.
   - Trong `Stat` và trong `Delete` (dòng 128): lấy tag bằng `GetFileInformationByHandleEx(FileAttributeTagInfo)` trên handle mở với `FILE_FLAG_OPEN_REPARSE_POINT`, hoặc `FindFirstFileW` trên chính đường dẫn đó.
   - Chưa kiểm chứng: thư mục OneDrive có lộ thuộc tính reparse cho tiến trình này hay không (Windows mặc định "nguỵ trang" placeholder). Dù kết quả thế nào, bước này vẫn cần để các loại reparse khác không bị coi nhầm là liên kết.

5. `tests/core/fakes/FakeFileSystem.h`
   - `AddDir` / `AddFile` đã nhận `flags`; đảm bảo `Enumerate` và `Stat` trả lại `EntryFlag_Symlink`.
   - Override `CopyLink`: tạo node cùng cờ ở đích, **không** copy các node con; ghi lại danh sách lời gọi để test kiểm tra.
   - `Delete` trên node có `EntryFlag_Symlink`: chỉ xoá node đó, giữ các node con (mô phỏng "chỉ gỡ liên kết").

**Test.** Thêm vào `tests/core/JobQueueTest.cpp`:

| Test | Kiểm tra |
|---|---|
| `Job_CopyDoesNotDescendIntoDirLink` | `/src/link` là thư mục có cờ Symlink, bên trong có file. Copy `/src` → `/dst`: `CopyLink` được gọi đúng một lần cho `/src/link`; không có `/dst/src/link/<file>`; `filesTotal` đếm liên kết là 1 mục. |
| `Job_MoveAcrossVolumesKeepsLinkTarget` | Hai volume khác nhau. Move `/src` chứa liên kết: sau job, các node phía sau liên kết nguồn **vẫn còn**, liên kết nguồn đã mất, liên kết đích đã có. |
| `Job_CopyLinkLoopTerminates` | Liên kết trỏ về tổ tiên; job kết thúc `Completed` trong thời gian chờ của test. |
| `Job_CopyLinkUnsupportedAsksUser` | `CopyLink` trả `NotSupported`; handler chọn Skip → `filesSkipped == 1`, job `Completed`; với Move thì thư mục nguồn được giữ lại. |
| `Job_CopyFileSymlinkUsesCopyLink` | Symlink file đi qua `CopyLink`, không qua `Copy`. |

Thêm vào `tests/platform/win32/Win32FileSystemTest.cpp` (đã có test junction; dùng lại cách tạo):

| Test | Kiểm tra |
|---|---|
| `Win32Fs_CopyLinkJunction` | Junction được tạo lại ở đích, trỏ cùng chỗ; nội dung đích không bị nhân bản. |
| `Win32Fs_EnumerateMarksOnlyNameSurrogates` | Junction có `EntryFlag_Symlink`; thư mục thường thì không. |
| `Win32Fs_DeleteDoesNotFollowJunction` (đã có) | Phải vẫn xanh sau khi `Delete` đổi sang kiểm tra theo reparse tag. |

Test tạo symlink (không phải junction) phải tự bỏ qua khi `CreateSymbolicLinkW` trả `ERROR_PRIVILEGE_NOT_HELD`.

**Xong khi:** các test trên xanh; test `Job_*` cũ không đổi kết quả.

---

## A9 — So sánh đường dẫn theo quy tắc của hệ thống file

**Vấn đề.** `IsUnder` và các phép `==` trên `Path` trong `JobQueue.cpp` (dòng 61, 378, 383, 442, 451) so byte. Trên Windows, `C:/Foo` và `c:/foo` là một: kiểm tra "copy thư mục vào chính nó" lọt, "copy vào chính thư mục chứa nó" không nhận ra để đổi tên `(2)`. Khoá watch trong `VirtualFS` (`Path::Str()`) cũng vậy: cùng một thư mục, hai cách viết → hai lần theo dõi, hai lần liệt kê lại. UI đã tự xử lý bằng `SamePathCI` ([MainWindow.cpp:48](../../src/ui/win32/MainWindow.cpp)); Core thì chưa.

**Quyết định thiết kế.** Core không tự gấp hoa/thường Unicode. Platform cung cấp một **khoá so sánh** cho đường dẫn, thuần xử lý chuỗi, không I/O.

**Thay đổi.**

1. `src/core/ports/IFileSystem.h`:

   ```cpp
   // Khoá để so sánh hai đường dẫn theo quy tắc của hệ thống file (hoa/thường, dấu '/' cuối).
   // Thuần xử lý chuỗi: KHÔNG I/O, gọi được từ mọi luồng kể cả UI thread. Mặc định: bỏ '/' cuối (trừ root).
   virtual Utf8 PathKey(const Path& path) const;
   ```

   Hiện thực mặc định đặt trong `src/core/model/Path.cpp` dưới dạng hàm tự do `Utf8 DefaultPathKey(const Path&)` để fake và platform dùng lại.

2. `src/platform/win32/Win32FileSystem.cpp`: `PathKey` = `DefaultPathKey` → UTF-16 → `LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE)` → UTF-8. Không phân giải tên 8.3, `subst`, hay liên kết (chấp nhận).

3. `src/core/JobQueue.cpp`: thay `IsUnder(a, b)` và các phép `a == b` giữa đường dẫn bằng hai hàm nội bộ `SamePath(a, b)` và `IsUnder(child, parent)` làm việc trên `fs_.PathKey(...)`. Tính khoá của `targetDir` một lần cho mỗi job.

4. `src/core/VirtualFS.cpp`: khoá của `watches` dùng `fs.PathKey(dir)`. `Flush` cần `Path` gốc để liệt kê → lưu `Path dir` trong `DirWatch`, không dựng lại từ khoá (dòng 329 hiện làm `Path dir(key)`).

5. `tests/core/fakes/FakeFileSystem.h`: thêm công tắc `SetCaseInsensitive(bool)`; khi bật, `PathKey` hạ ASCII về chữ thường và việc tra `nodes_` cũng theo khoá đó.

6. UI: đổi thân `SamePathCI` / `IsSameOrInside` trong `MainWindow.cpp` sang dùng `fs_.PathKey` để chỉ còn một định nghĩa. Giữ nguyên tên hàm và mọi chỗ gọi.

**Test.** `Job_CopyIntoSelfDifferentCase` (đích `/SRC/sub`, nguồn `/src` → lỗi `InvalidName`), `Job_CopySameDirDifferentCaseMakesUniqueName`, `Vfs_SubscribeSameDirDifferentSpellingSharesWatch` (đếm `Watch()` trên `FakeWatcher` = 1), `Win32Util_PathKey` (hoa/thường, tiếng Việt có dấu, `/` cuối, root `C:/`, UNC).

**Xong khi:** không còn phép so sánh đường dẫn theo byte trong `JobQueue.cpp` và `VirtualFS.cpp`.

---

## A4 — Tách cài đặt và dữ liệu dùng chung khỏi `session.txt`

**Vấn đề.** Mỗi cửa sổ là một tiến trình; cửa sổ nào đóng sau cùng ghi đè toàn bộ `session.txt` bằng bản trong bộ nhớ của nó. Cài đặt được cứu bằng thông điệp `ExplorerPlus.SettingsChanged` + `ApplySettingsFromSession`, nhưng hàm đó ([MainWindow.cpp:557](../../src/ui/win32/MainWindow.cpp)) **không** nạp lại `pinned` và `recentHidden`. Ghim thư mục ở cửa sổ A rồi đóng cửa sổ B sau → mất ghim. Cơ chế hiện tại cũng dựa vào việc mọi cửa sổ kịp nhận thông điệp trước khi tự ghi.

**Quyết định thiết kế.** Làm đúng như `workspaces.txt` đã làm: dữ liệu dùng chung nằm ở file riêng, mỗi thay đổi là đọc lại → sửa → ghi → báo.

| File | Nội dung | Ai ghi, khi nào |
|---|---|---|
| `settings.txt` (mới) | `confirmTrash`, `fileDialogs`, `menuStyle`, `recentIgnore`, `recentIgnoreTypes`, `recentShow`, `recentCount`, `workspaces`, `workspaceMaxTabs`, `jumpList`, `jumpShortcut`, `pin`, `recentHide` | Cửa sổ vừa đổi giá trị, ngay lúc đổi |
| `session.txt` | `tab`, `activePane`, `window`, `dualPane`, `sidebar`, `showHidden`, `view`, `extensions`, `preview`, `previewWidth`, `colWidths`, `colOrder`, `sidebarCollapsed` | Mỗi cửa sổ khi đóng (cửa sổ đóng sau cùng thắng — chấp nhận, vì là bố cục riêng của cửa sổ) |

**Thay đổi.**

1. File mới `src/ui/win32/Settings.h` / `.cpp`:
   - `struct SharedSettings` chứa đúng các trường ở hàng `settings.txt` (chuyển từ `Session` sang).
   - `SharedSettings LoadSharedSettings(const Path& file)`, `void SaveSharedSettings(const Path& file, const SharedSettings&)` — cùng định dạng `key=value`, cùng tên khoá như hiện tại, ghi file tạm rồi thay thế như `SaveSession`.
   - `void UpdateSharedSettings(const Path& file, const std::function<void(SharedSettings&)>& edit)`: đọc lại file → áp `edit` → ghi. Bọc bằng named mutex `Local\ExplorerPlus.Settings` để hai cửa sổ không ghi chồng nhau.
   - Dời `kSettingsChangedMessage` (đang ở [MainWindow.cpp:36](../../src/ui/win32/MainWindow.cpp)) và hàm broadcast về đây.

2. `Session` ([Session.h](../../src/ui/win32/Session.h)): bỏ các trường đã chuyển. `LoadSession` **vẫn đọc** các khoá cũ vào một `SharedSettings legacy` trả kèm, phục vụ chuyển đổi; `SaveSession` không ghi chúng nữa.

3. Chuyển đổi một lần, khi khởi động: nếu `settings.txt` chưa tồn tại, ghi nó từ `legacy`. Đặt cạnh `MigrateLegacyInstall()`. Không xoá khoá cũ khỏi `session.txt` bằng tay; lần lưu phiên kế tiếp tự bỏ.

4. `MainWindow`:
   - Thêm thành viên `SharedSettings shared_`; các trường `confirmTrash_`, `pinned_`, `recentHidden_`, `jumpShortcuts_`… hoặc thay bằng `shared_.x`, hoặc giữ và đồng bộ hai chiều ở đúng hai hàm (`ApplyShared()` và các chỗ ghi). Chọn cách ít dòng thay đổi hơn.
   - Mọi chỗ đang sửa dữ liệu dùng chung (`PinFolder`, `UnpinFolder`, `HideRecent`, `ToggleJumpShortcut`, `ApplySettings`, nhánh "bỏ mục khỏi jump list" trong `UpdateJumpListNow`, thả vào mục Đã ghim trong `OnDrop`) gọi `UpdateSharedSettings(...)` với lambda **chỉ sửa đúng phần tử liên quan** (thêm một pin, không gán cả danh sách), rồi broadcast.
   - `ApplySettingsFromSession` → đổi tên `ReloadSharedSettings`, đọc `settings.txt`, nạp **mọi** trường kể cả `pinned` và `recentHidden`, gọi `ApplyRecentFilter()`, `UpdateJumpListNow()`, vẽ lại.
   - `SaveSessionNow` không còn đụng tới dữ liệu dùng chung.

5. ARCHITECTURE.md §11.1 (hàng `Session`), §11.2, §12: cập nhật mô tả file.

**Test.** `Session.cpp` / `Settings.cpp` hiện nằm trong target ứng dụng nên không có test. Trong mục này chỉ cần thêm `tests/platform/win32/SettingsTest.cpp` nếu tách được phần parse thành hàm không phụ thuộc `HWND` (nhận/ trả chuỗi); nếu việc tách kéo theo quá nhiều thay đổi thì bỏ, A2 bước 3 sẽ đưa phần parse về Core kèm test.

Chạy thử bằng tay, bắt buộc:
1. Mở hai cửa sổ. Ghim thư mục ở A → B hiện ngay. Đóng A, rồi đóng B, mở lại → còn ghim.
2. Như trên với: ẩn một mục Gần đây, thêm jump shortcut, đổi một tuỳ chọn trong Cài đặt.
3. Nâng cấp: chép một `session.txt` kiểu cũ có `pin=` → khởi động → `settings.txt` được tạo, ghim còn nguyên.

**Xong khi:** ba kịch bản trên đúng; `session.txt` mới không còn khoá dùng chung.

---

## A6 — Đóng app không treo

**Vấn đề.** `MainWindow::OnDestroy` ([MainWindow.cpp:672](../../src/ui/win32/MainWindow.cpp)) gọi `vfs_.reset()`, `icons_.reset()`, `runner_.reset()`; cả ba `join()` luồng của mình. Một luồng đang kẹt trong lời gọi OS trên ổ mạng chết (`FindFirstFileExW`, shell extension) giữ UI thread tới khi OS hết hạn chờ (hàng chục giây). §12 ghi "join worker (có timeout)" nhưng chưa có.

**Quyết định thiết kế.** Không thể huỷ một lời gọi OS đang chặn, và `detach` thì luồng sẽ dùng `fs_` đã bị huỷ. Vì mỗi cửa sổ là một tiến trình, cách an toàn và nhỏ nhất là **canh giờ rồi kết thúc tiến trình**, nhưng chỉ sau khi mọi thao tác ghi đã dừng sạch.

**Thay đổi** (`MainWindow::OnDestroy`):

1. Giữ nguyên phần đầu tới hết `jobs_.reset()` — bước này chờ job huỷ xong và file ghi dở được dọn, **không** nằm trong vùng canh giờ. `shellOps_.reset()` cũng vậy.
2. Ngay sau `jobs_.reset()`: `ShowWindow(hwnd_, SW_HIDE)`, rồi khởi động một luồng canh: chờ trên một event tối đa 3 giây; hết giờ mà event chưa được đặt → `TerminateProcess(GetCurrentProcess(), 0)`.
3. Chạy `tabs_.reset(); vfs_.reset(); icons_.reset(); runner_.reset(); host_.Detach();` như cũ, đặt event, `join` luồng canh, `PostQuitMessage(0)`.
4. Phiên đã được lưu từ trước đó trong `OnClose` / `EnterBackgroundMode`; xác nhận không còn lần ghi file nào sau điểm 2. Nếu có (ví dụ ghi workspaces), dời lên trước.
5. `SearchWindow`: xem A11 — luồng tìm kiếm cũng phải nằm trong vùng canh giờ.

Hằng số 3 giây đặt tên rõ (`kShutdownGraceMs`) cạnh các hằng timer khác.

**Kiểm tra bằng tay.** Mở tab tới một share mạng, ngắt mạng trong lúc đang liệt kê, đóng cửa sổ → tiến trình biến mất trong ≤ ~3 giây, `session.txt` vẫn đúng. Lặp lại khi đang có job copy: file đích ghi dở phải được dọn (bước 1 không bị cắt).

**Xong khi:** hai kịch bản trên đúng; đóng app bình thường không chậm đi.

---

## A5 — Worker của VirtualFS không chặn nhau giữa các ổ

**Vấn đề.** `VirtualFS::Impl` có một pool cố định `workerCount = 2` ([VirtualFS.cpp:162](../../src/core/VirtualFS.cpp)) cho `Load`, `Flush`, `ProbeDirectory`, `BuildView`. Hai lời gọi kẹt trên một ổ mạng chết làm mọi tab — kể cả tab ở ổ cục bộ — không điều hướng được. `CancellationToken` không ngắt được lời gọi đang chặn.

**Quyết định thiết kế.** Xếp hàng theo **gốc đường dẫn** (ổ đĩa hoặc share); mỗi gốc chạy tối đa 2 việc I/O cùng lúc; sắp xếp thuần CPU có luồng riêng.

**Thay đổi** (chỉ trong `VirtualFS.cpp`, API công khai không đổi trừ `VirtualFSOptions`):

1. `VirtualFSOptions`: thay `workerCount` bằng `size_t perRootConcurrency = 2; size_t maxIoThreads = 8;`. Sửa mọi chỗ khởi tạo (test, `MainWindow`).
2. Khoá gốc: `fs.PathKey(Path(dir.Str().substr(0, PathRootLength(dir.Str()))))` (cần A9). Đường dẫn rỗng / ảo (This PC) dùng khoá `""`.
3. Cấu trúc: `std::unordered_map<Utf8, RootQueue>`, mỗi `RootQueue { std::deque<task>; size_t running; }`. Luồng I/O được tạo theo nhu cầu tới `maxIoThreads`; một luồng rảnh lấy việc từ bất kỳ gốc nào có `running < perRootConcurrency`. Luồng rảnh quá 30 giây tự thoát (giữ tối thiểu 1).
4. Khi cả `maxIoThreads` luồng đều đang kẹt: việc mới xếp hàng như cũ. Không tạo thêm luồng vô hạn.
5. `BuildView` (không I/O) chạy trên một luồng CPU riêng, không qua hàng đợi theo gốc. `Load` vẫn liệt kê rồi sắp xếp trên cùng luồng I/O.
6. `Shutdown` giữ thứ tự hiện có: gỡ watch → dừng timer → dừng và join mọi luồng.

**Test** (`tests/core/TabManagerTest.cpp` hoặc file mới `VirtualFSTest.cpp`):

| Test | Kiểm tra |
|---|---|
| `Vfs_SlowRootDoesNotBlockOtherRoot` | `SetDelay` 2 giây cho ba thư mục dưới gốc `//slow/share/`; `Load` cả ba, rồi `Load` một thư mục dưới `/` → callback của thư mục sau về trước khi các thư mục chậm xong. |
| `Vfs_PerRootConcurrencyIsBounded` | Fake đếm số `Enumerate` đồng thời trên cùng một gốc; không vượt `perRootConcurrency`. |
| `Vfs_BuildViewNotBlockedByIo` | Mọi luồng I/O đang chờ; `BuildView` vẫn trả kết quả. |
| `Vfs_ShutdownWithQueuedTasks` | Huỷ `VirtualFS` khi còn việc xếp hàng: không callback nào chạy sau đó, không treo. |

`FakeFileSystem` chưa có đường dẫn UNC trong các test hiện tại; kiểm tra `PathRootLength("//slow/share/x")` và bổ sung fake nếu cần.

**Xong khi:** các test trên xanh và toàn bộ `Tabs_*` cũ vẫn xanh.

---

## A7 — Debounce watcher thích ứng

**Vấn đề.** Mỗi đợt sự kiện → liệt kê lại **toàn bộ** thư mục sau đúng 100 ms ([VirtualFS.cpp:313](../../src/core/VirtualFS.cpp)). Tải xuống hoặc giải nén vào một thư mục lớn đang mở sinh sự kiện liên tục → liệt kê lại khoảng 10 lần mỗi giây. `Flush` dùng `CancellationToken{}` nên không dừng được khi tab đã rời đi. (`many-files.md` gọi việc này là P6.)

**Quyết định thiết kế.** Không vá snapshot theo `ChangeBatch` (lý do ở ARCHITECTURE.md §8.2 vẫn đúng). Chỉ giãn nhịp theo chi phí thật của lần liệt kê trước.

**Thay đổi** (`VirtualFS.cpp`):

1. `DirWatch`: thêm `Clock::duration lastListCost{0}` và `CancellationSource flushCancel`.
2. `Flush`: đo thời gian `Enumerate`, lưu vào `lastListCost` (dưới `subMutex`). Truyền `flushCancel.Token()` thay cho token rỗng.
3. `OnChange`: độ trễ = `clamp(max(options.debounce, 4 × lastListCost), options.debounce, options.maxDebounce)`. Thêm `std::chrono::milliseconds maxDebounce{2000}` vào `VirtualFSOptions`.
4. `Unsubscribe` (subscription cuối) và `Shutdown`: gọi `flushCancel.Cancel()` trước khi gỡ.
5. `Flush` nhận `Cancelled` → không phát callback, không đặt `broken`.

**Test.** `Vfs_DebounceGrowsWithListCost`: thư mục có `SetDelay(300ms)`, `FakeWatcher::Fire()` liên tục trong 3 giây → số lần `Enumerate` ≤ 4 (hiện tại sẽ là khoảng 7–8). `Vfs_FastDirKeepsBaseDebounce`: thư mục không trễ vẫn cập nhật trong ~100–200 ms. `Vfs_UnsubscribeCancelsRelist`: huỷ đăng ký khi `Enumerate` đang chờ → callback không được gọi, lời gọi `Enumerate` kết thúc sớm vì token.

**Xong khi:** test xanh; `Tabs_*` liên quan watcher không đổi kết quả.

---

## A10 — Bỏ I/O đồng bộ trên UI thread

**Vấn đề.** Trái QĐ-2 ở ba chỗ, đều là `GetFileAttributesW` trên đường dẫn có thể là ổ mạng:

| Chỗ | Lúc chạy |
|---|---|
| [MainWindow.cpp:2420](../../src/ui/win32/MainWindow.cpp) `ChooseDropEffect` | mỗi lần chuột di chuyển khi kéo qua mục "Đã ghim" |
| [MainWindow.cpp:2553](../../src/ui/win32/MainWindow.cpp) `OnDrop` (nhánh pin) | lúc thả |
| [MainWindow.cpp:3580](../../src/ui/win32/MainWindow.cpp) mở nhiều mục từ menu | lúc bấm |

**Thay đổi.**

1. Kéo-thả vào "Đã ghim": `ChooseDropEffect` với `dir.Empty()` không kiểm tra thuộc tính nữa; trả `LINK` (hoặc `COPY`) nếu được phép. `OnDrop` nhánh pin: `runner_->Post` kiểm tra thuộc tính từng đường dẫn trên luồng nền → `host_.PostToUI` gọi `PinFolder` cho các mục là thư mục. Không có thư mục nào → không làm gì.
2. Mở nhiều mục: gom cả vòng lặp vào một `runner_->Post`: phân loại trên luồng nền, file thì `ShellExecuteW` tại đó, thư mục thì gom danh sách rồi `PostToUI` gọi `OpenTab`.
3. Mọi lambda `PostToUI` bắt `this` phải an toàn khi cửa sổ đã đóng: `Win32AppHost::Detach` đã bỏ hàng đợi, và `runner_` bị huỷ trước `host_.Detach()` — giữ đúng thứ tự đó.
4. `TypeName` ([MainWindowPaint.cpp:224](../../src/ui/win32/MainWindowPaint.cpp)) gọi `SHGetFileInfoW` với `SHGFI_USEFILEATTRIBUTES`: chỉ tra registry, có cache theo đuôi file. **Để nguyên**, chỉ thêm một dòng comment nêu lý do.

Rà thêm một lượt: `grep` trong `src/ui/win32` các tên `GetFileAttributes`, `PathFileExists`, `CreateFileW`, `FindFirstFile`, `fs_.` và xác nhận mỗi chỗ còn lại đều nằm trong lambda của `runner_` / luồng nền, hoặc chỉ chạm `%APPDATA%`. Ghi kết quả rà vào mô tả commit.

**Kiểm tra bằng tay.** Kéo thư mục từ Explorer vào "Đã ghim" (được ghim); kéo một file (không ghim gì); chọn 3 file + 2 thư mục → Open (file mở bằng app mặc định, thư mục thành tab).

---

## A11 — Luồng tìm kiếm có chủ

**Vấn đề.** `SearchWindow` chạy `RunFileSearch` trên `std::thread(...).detach()` với một `Win32FileSystem` cục bộ ([SearchWindow.cpp:508](../../src/ui/win32/SearchWindow.cpp)). Luồng tự sống nhờ `shared_ptr<Shared>`, nên không có use-after-free, nhưng khi thoát app không ai chờ nó: tiến trình có thể kết thúc khi luồng đang giữa lời gọi shell/CRT, và nhiều lần tìm liên tiếp để lại nhiều luồng chạy tới khi tự thấy cờ huỷ.

**Thay đổi.**

1. `SearchWindow` giữ `std::thread worker_` thay vì detach. Bắt đầu lần tìm mới: huỷ token cũ, chuyển luồng cũ vào `std::vector<std::thread> retiring_`; mỗi lần nhận thông báo "finished" thì join các luồng đã xong.
2. Thêm `SearchWindow::Shutdown()`: huỷ token, join `worker_` và `retiring_`. Gọi trong `MainWindow::OnDestroy`, **bên trong** vùng canh giờ của A6 (luồng có thể đang kẹt ở ổ mạng).
3. Không đổi `Core/FileSearch`.

Ghi chú về `ShellFileOperation` (đường thực thi thứ hai, bỏ qua `JobQueue`): đây là lựa chọn có chủ ý qua Cài đặt, **không sửa**. Chỉ bổ sung vào ARCHITECTURE.md §9 một câu nêu rõ: ở chế độ này lane theo ổ, tạm dừng và chính sách xung đột của Core không áp dụng.

---

## A3 — Lane theo ổ vật lý dùng chung giữa các cửa sổ

**Vấn đề.** QĐ-5: các job ghi vào cùng một ổ vật lý chạy tuần tự. Từ khi bỏ single-instance (2026-11-14), mỗi cửa sổ là một tiến trình có `JobQueue` riêng → hai cửa sổ cùng copy vào một HDD chạy song song. Quyết định chỉ còn đúng trong phạm vi một cửa sổ.

**Quyết định thiết kế.** Giữ mô hình đa tiến trình; thêm một khoá liên tiến trình cho mỗi lane. Core chỉ biết một port trừu tượng.

**Thay đổi.**

1. Port mới `src/core/ports/ILaneLock.h`:

   ```cpp
   // Khoá liên tiến trình cho một lane của JobQueue (một ổ vật lý). Xem docs/ARCHITECTURE.md §9, QĐ-5.
   class ILaneLock {
   public:
       virtual ~ILaneLock() = default;
       // Chờ tới khi giành được lane `key` hoặc bị huỷ. true = đã giữ; phải gọi Release trên CÙNG luồng.
       // Hiện thực phải tự thăm dò token (không chặn vô hạn).
       virtual bool Acquire(const Utf8& key, const CancellationToken& cancel) = 0;
       virtual void Release(const Utf8& key) = 0;
   };
   ```

   Thêm vào `IPlatform.h`. `JobQueue` nhận `ILaneLock*` tuỳ chọn qua constructor (mặc định `nullptr` = hành vi hiện tại, để test cũ không đổi).

2. `JobQueue::LaneLoop`: sau khi lấy được job và trước `RunJob`, nếu có `laneLock_` và `laneKey != "?"` thì `Acquire(laneKey, job.cancel.Token())`; thất bại do huỷ → đặt `Cancelled` như nhánh huỷ hiện có. `Release` ngay sau `RunJob`. Trong lúc chờ, trạng thái vẫn là `Queued`; `started` chỉ đặt `true` sau khi giành được khoá, để `Pause` / `Cancel` / `RunNow` trên job đang chờ hoạt động như với job còn trong hàng đợi.
   - `RunNow` (`StartDetached`) **không** lấy khoá — đúng nghĩa "chạy ngay, bỏ qua hàng đợi".
   - Job đang chờ khoá mà người dùng bấm RunNow: luồng lane phải bỏ chờ. Cách làm: `Acquire` nhận thêm một token "bỏ chờ" riêng của lần chờ đó, hoặc lane thăm dò `job.started` mỗi vòng chờ ngắn. Chọn cách nào cũng được, miễn có test.
   - Lane key `"?"` (không xác định được ổ): không khoá.

3. `src/platform/win32/Win32LaneLock.h` / `.cpp`: named mutex `Local\ExplorerPlus.Lane.<hex của hash 64-bit của PathKey(key)>`. `Acquire`: vòng `WaitForSingleObject(h, 100)` + kiểm tra token; `WAIT_ABANDONED` tính là giành được (tiến trình giữ khoá đã chết). Mutex Win32 phải được nhả trên đúng luồng đã giành — luồng lane đáp ứng điều này. Giữ handle theo key trong một map có mutex.

4. `MainWindow`: tạo `Win32LaneLock` cạnh các dịch vụ khác, truyền vào `JobQueue`. Huỷ **sau** `jobs_`.

5. UI: job đang chờ lane của cửa sổ khác hiện là `Queued` — đủ dùng. Nếu muốn hiện "chờ thao tác ở cửa sổ khác" thì thêm một cờ vào `JobProgress`; không bắt buộc trong mục này.

**Test.** Core, với `FakeLaneLock` (một `std::mutex` theo key, dùng chung cho hai `JobQueue` trong cùng test):

| Test | Kiểm tra |
|---|---|
| `Job_LaneLockSerializesAcrossQueues` | Hai `JobQueue`, cùng fake fs và cùng `FakeLaneLock`, mỗi bên một job copy chậm vào cùng volume → không có thời điểm nào cả hai cùng `Running`. |
| `Job_LaneLockDifferentVolumesRunInParallel` | Hai volume khác nhau → có thời điểm cả hai cùng `Running`. |
| `Job_CancelWhileWaitingForLaneLock` | Job thứ hai bị huỷ khi đang chờ → `Cancelled`, không chạy. |
| `Job_RunNowBypassesLaneLock` | `RunNow` trên job đang chờ → chạy song song. |
| `Job_NoLaneLockKeepsOldBehaviour` | `laneLock == nullptr` → như cũ. |

Platform: `Win32LaneLock_ExcludesSecondHolder` (hai luồng, cùng key), `Win32LaneLock_CancelStopsWaiting`.

Kiểm tra bằng tay: hai cửa sổ, mỗi cửa sổ copy một file lớn vào cùng ổ → cái thứ hai đứng ở "Queued" tới khi cái đầu xong; đóng đột ngột cửa sổ đầu (Task Manager) → cái thứ hai chạy tiếp.

**Xong khi:** các test xanh; cập nhật ARCHITECTURE.md §9 (QĐ-5 áp dụng liên tiến trình) và §12.

---

## A8 — JobQueue: bớt bộ nhớ khi quét, thu hồi luồng

**Vấn đề.**
- `Scan` giữ `std::vector<WorkItem>` với hai `Path` đầy đủ cho mỗi mục ([JobQueue.cpp:51](../../src/core/JobQueue.cpp)). Một triệu file với đường dẫn ~100 ký tự ≈ vài trăm MB trước khi copy byte đầu tiên. `RunDelete` tương tự với `Item{Path, bool}`.
- `detached_` (luồng `RunNow`) và luồng của mỗi `Lane` chỉ được join trong destructor: chạy lâu, nhiều share mạng → luồng rỗi tích lại.

**Quyết định thiết kế.** Giữ mô hình "quét hết rồi chạy" (cần tổng số để hiện tiến độ); chỉ nén cách lưu.

**Thay đổi.**

1. Lưu dạng cây nén, dùng chung cho copy/move và delete:

   ```cpp
   struct ScanNode {
       uint32_t parent;       // chỉ số nút cha; kNoParent với mục gốc
       uint32_t nameOffset;   // vào nameArena
       uint16_t nameLength;
       uint8_t  kind;         // File | Directory | Link
       uint8_t  reserved;
       uint32_t top;          // chỉ số trong request.sources
       uint64_t size;
   };
   struct ScanTree { std::vector<ScanNode> nodes; std::string nameArena; };
   ```

   Mục gốc lưu tên đích (sau khi đã qua `UniqueName`) trong arena; đường dẫn nguồn của mục gốc lấy từ `request.sources[top]`. Đường dẫn nguồn/đích của nút con dựng lại khi cần bằng cách đi ngược `parent`. Vì các nút được thêm theo thứ tự duyệt, `ExecuteItems` giữ một cache `Path` của thư mục cha gần nhất để không dựng lại cho từng file cùng thư mục.

2. `skippedDirs` trong `ExecuteItems` (hiện là `vector<Path>` + `IsUnder` cho từng mục — O(n·k)): thay bằng `std::vector<bool> skipped` theo chỉ số nút; một nút bị bỏ qua nếu cha nó bị bỏ qua. `keep` trong `RunDelete` (`std::set<Utf8>`) cũng chuyển sang theo chỉ số nút.

3. Thu hồi luồng:
   - `RunJob` chạy qua `StartDetached` ghi id luồng của mình vào `finishedDetached_` khi xong; `Submit` / `ClearFinished` join và gỡ các luồng đó (cùng cách `ShellFileOperations::JoinFinished` đang làm).
   - `LaneLoop`: chờ `wakeCv_` có hạn 30 giây; hết hạn mà hàng đợi trống → tự gỡ `Lane` khỏi `lanes_` (dưới `mutex_`), chuyển `std::thread` của mình sang danh sách chờ join. Router tạo lane mới khi cần. Chú ý race: router `push_back` vào lane đúng lúc lane tự gỡ — cả hai đều làm dưới `mutex_`, và lane kiểm tra lại hàng đợi sau khi giành khoá.

**Test.** Mọi test `Job_*` hiện có là lưới an toàn chính (hành vi không đổi). Thêm: `Job_DeepTreeCopy` (cây 10 cấp × nhiều thư mục: đích khớp nguồn từng đường dẫn), `Job_SkippedDirSkipsDescendantsOnly` (thư mục anh em cùng tiền tố tên, ví dụ `a` và `ab`, không bị bỏ qua nhầm), `Job_IdleLaneExitsAndRestarts` (cho phép rút ngắn hạn 30 giây qua một tuỳ chọn chỉ dùng cho test), `Job_RunNowThreadsAreReaped`.

**Xong khi:** test xanh; đo nhanh bằng fake 500.000 file cho thấy bộ nhớ đỉnh của giai đoạn quét giảm rõ (ghi con số trước/sau vào commit).

---

## A2 — Kéo logic nghiệp vụ từ `MainWindow` về Core

**Vấn đề.** `MainWindow.cpp` 4.458 dòng + `MainWindowPaint.cpp` 1.758 dòng, trong khi cả Core khoảng 2.300 dòng `.cpp`. Selection, type-ahead, quy tắc drop effect, làm sạch tên file, lọc Recent, session, workspaces và mọi lệnh nằm ở `ui/win32`: không có test, và bản macOS phải viết lại. Mục tiêu §1 ("logic viết một lần trong Core, kiểm thử không cần OS") chưa đạt. `AppController` trong sơ đồ §2 không tồn tại.

**Nguyên tắc.** Làm dần, mỗi bước một commit, **hành vi không đổi**. Mỗi bước: chuyển hàm thuần về Core kèm test → `MainWindow` gọi hàm Core → xoá bản cũ. Không tạo `AppController` trước khi có đủ thứ để nó điều phối.

### Bước 1 — `core/Selection.{h,cpp}`

Hàm thuần trên `DirectoryView` + `Selection`, trả `Selection` mới:

```cpp
Selection SelectSingle(const DirectoryView&, size_t row);
Selection ToggleRow(const DirectoryView&, const Selection& current, size_t row);                 // Ctrl+bấm
Selection ExtendTo(const DirectoryView&, const Selection& current, size_t row);                  // Shift+bấm / Shift+mũi tên
Selection SelectAllRows(const DirectoryView&);
Selection ApplyMarquee(const DirectoryView&, std::span<const uint32_t> base,
                       std::span<const size_t> rowsInBox, bool toggle);                          // khung chọn
std::optional<size_t> RowOfEntry(const DirectoryView&, uint32_t entry);
std::optional<size_t> FindByPrefix(const DirectoryView&, std::string_view prefix, size_t startRow);   // type-ahead
```

Nguồn để chuyển: `MainWindow::SelectRow`, `SetFocusRow`, `SelectAll`, `RowOfEntry`, phần tính vùng chọn của `UpdateMarquee`, phần tìm của `OnChar`. Hình học (hàng nào nằm trong khung) ở lại UI; UI chỉ đưa vào danh sách hàng.

Lưu ý hiệu năng: `RowOfEntry` hiện tìm tuyến tính trong `order`; khi chuyển, giữ nguyên độ phức tạp, đừng tối ưu trong cùng commit.

Test `Sel_*`: bấm đơn, Ctrl bật/tắt, Shift từ anchor theo cả hai chiều, Shift khi anchor đã bị lọc mất, marquee thường / Ctrl, type-ahead quay vòng và so khớp không phân biệt hoa thường.

### Bước 2 — `core/FileNames.{h,cpp}` và `core/DropPolicy.{h,cpp}`

- `CleanFileName` / `StemSelectionEnd` (đang ở `MainWindow.cpp`): chuyển thành hàm thuần UTF-8 nhận `NameRules { Utf8 invalidChars; bool trimTrailingDotAndSpace; std::span<const std::string_view> reservedNames; }`. Platform cung cấp `NameRules` (thêm `IEnvironment::FileNameRules()`), UI chuyển đổi UTF-16 ↔ UTF-8 ở biên.
- `ChooseDropEffect`: tách phần quyết định thành

  ```cpp
  enum class DropEffect { None, Copy, Move, Link };
  struct DropQuery { bool ctrl, shift, alt; bool sameVolume; bool targetIsSourceOrInside; bool alreadyInTarget; unsigned allowedMask; };
  DropEffect DecideDropEffect(const DropQuery&);
  ```

  UI tự tính các cờ đầu vào (dùng `PathKey` của A9) và ánh xạ sang `DROPEFFECT_*`.

Test `Names_*`, `Drop_*` theo bảng hành vi ở ARCHITECTURE.md §11.1 (mục Kéo-thả, F2).

### Bước 3 — Session, Settings, Workspaces về Core

- Chuyển phần **parse / serialize** của `Session.cpp`, `Settings.cpp` (A4), `Workspaces.cpp` sang `core/persist/` dưới dạng `Utf8 Serialize(const X&)` / `X Parse(std::string_view)`. Không I/O trong Core.
- `WINDOWPLACEMENT` thay bằng `struct WindowPlacement { int showState; int left, top, right, bottom; uint32_t flags; }` trong Core; UI chuyển đổi.
- Đọc/ghi file: thêm `IEnvironment::ReadUserFile(name)` / `WriteUserFileAtomic(name, bytes)` (Win32: ghi tạm + `MoveFileExW`, như hiện tại).
- `ApplyRecentFilter` → `core/RecentFilter.{h,cpp}`: hàm thuần `(all, settings) → filtered`.

Test `Persist_*`: khứ hồi serialize → parse; đọc được file kiểu cũ (các khoá `columns`, `recentHideFolders`); dòng lỗi bị bỏ qua không làm hỏng phần còn lại.

### Bước 4 — `core/AppController.{h,cpp}`

Chỉ làm sau khi xong ba bước trên.

```cpp
class AppController {
public:
    AppController(const PlatformPorts& ports, AppControllerOptions = {});
    TabManager& Tabs();  JobQueue& Jobs();  VirtualFS& Vfs();

    // Lệnh — mỗi lệnh là một hàm, chạy trên UI thread, không chặn.
    void CopySelectionTo(PaneSide from, const Path& targetDir, bool move);
    void DeleteSelection(PaneSide side, bool permanent);
    void Paste(const std::vector<Path>& sources, bool cut, const Path& targetDir);
    void CreateFolder(TabId tab, Utf8 name, std::function<void(Result<void>)> done);
    void Rename(TabId tab, uint32_t entry, Utf8 newName, std::function<void(Result<void>)> done);
    std::vector<Path> SelectedPaths(TabId tab) const;
};
```

- Sở hữu `VirtualFS`, `TabManager`, `JobQueue` theo đúng thứ tự tạo/huỷ hiện có trong `MainWindow`.
- `MainWindow` giữ: cửa sổ, input, bố cục, vẽ, hộp thoại, kéo-thả OLE, clipboard, menu Shell, chế độ `ShellFileOperation`. Các lệnh trong `MainWindow` (`CopyOrMoveToOtherPane`, `DeleteSelected`, `ClipboardPaste`, `BeginNewFolder`, `BeginRename`) thu lại thành: hỏi xác nhận (UI) → gọi `AppController`.
- `CreateFolder` / `Rename` cần một worker cho việc lẻ; dùng lại pool I/O của `VirtualFS` qua một hàm nội bộ, hoặc thêm một luồng nhỏ trong `AppController`. Không dùng `BackgroundRunner` (thuộc UI).
- `SubmitJob` (nhánh `windowsFileDialogs_`) ở lại `MainWindow`: UI quyết định gọi `AppController` hay `ShellFileOperations`.

Test `App_*` với các fake sẵn có: copy vùng chọn sang panel kia tạo đúng `JobRequest`; xoá với vùng chọn rỗng không làm gì; đổi tên trùng tên trả `AlreadyExists`; tạo thư mục xong thì tab focus vào thư mục mới (qua `pendingFocusName`).

**Mục tiêu đo được cho cả A2:** `MainWindow.cpp` giảm ít nhất 800 dòng; mọi hàm chuyển đi đều có test; không thay đổi nào nhìn thấy được với người dùng. Sau mỗi bước, chạy lại checklist "Đã kiểm tra bằng cách chạy app thật" ở ARCHITECTURE.md §11.1.

**Ngoài phạm vi:** lớp `Command` / command palette (§16 câu 4), chia nhỏ `MainWindowPaint.cpp`, bản macOS.

---

## A12 — Tài liệu, CMake, CI

Làm sau cùng, hoặc cập nhật dần khi từng mục xong.

1. `docs/ARCHITECTURE.md`:
   - Dòng trạng thái đầu file: bỏ "Bản đề xuất (Draft)… cần chốt trước khi viết code"; ghi phiên bản và ngày.
   - §2: sơ đồ còn `AppController` (chưa có cho tới A2 bước 4) và `IShellIntegration` (không tồn tại); thêm `IEnvironment`, `FileSearch`.
   - §7: các chữ ký lệch với code (`IIconProvider` có `GetClassIcon` / overlay; `Rename` nhận `string_view`; `GetVolume` trả `Result`; `TrashMany`, `ReadContent`, và các port/phương thức mới từ A1, A3, A9).
   - §7.1 và §14: số test ("22 test", "50 test") — thay bằng câu không cần cập nhật theo từng lần, hoặc cập nhật số.
   - §12: đoạn đầu mô tả single-instance như đang dùng; đưa phần "đã bỏ single-instance" lên làm mô tả chính, chuyển thiết kế cũ thành ghi chú lịch sử. Bỏ "join worker (có timeout)" hoặc trỏ tới A6.
   - §14: đường dẫn `tests/core/TestHarness.h` → `tests/common/TestHarness.h`.
   - §16 câu 3 (tìm kiếm "chưa thiết kế"): `FileSearch` đã có; viết lại thành phần mô tả ngắn.
2. `CMakeLists.txt`: nhánh `APPLE` liệt kê `src/platform/macos/*.mm` và `src/ui/macos/*.mm` chưa tồn tại. Thay bằng một `message(STATUS …)` nêu rõ chưa có mã nguồn macOS; giữ `DNFM_HAS_PLATFORM OFF`.
3. `cmake/CheckCoreIncludes.cmake`: thêm `filesystem`, `fstream`, `cstdio`, `stdio.h` vào danh sách cấm, để Core không thể I/O vòng qua port. Chạy thử: hiện không file nào trong `src/core` include các header này (xác nhận lại trước khi thêm).
4. CI: tài liệu §14 nói có CI nhưng repo không có cấu hình nào. **Hỏi chủ dự án trước** xem repo đẩy lên đâu (GitHub Actions hay hệ khác) rồi mới thêm; nếu là GitHub: một workflow `windows-latest` chạy configure → build → `ctest`, và một job `ubuntu-latest` chỉ build `dnfm_core` + `dnfm_core_tests` (`-DDNFM_BUILD_APP=OFF`).
5. `Huong_Dan_Kien_Truc_Dual_Native.md` ở gốc repo: tài liệu cũ đã bị ARCHITECTURE.md thay thế. Hỏi chủ dự án trước khi chuyển vào `docs/archive/`; không tự xoá.

---

## Phụ lục — Những điều không sửa, và vì sao

| Điểm | Lý do giữ nguyên |
|---|---|
| Liệt kê lại toàn bộ thay vì vá snapshot theo `ChangeBatch` | `sortKey` và `iconClass` chỉ platform tính được; A7 xử lý phần chi phí. Chỉ xét lại nếu đo thấy A7 chưa đủ. |
| Lane chỉ tính theo ổ **đích**, không tính ổ nguồn | Là nội dung của QĐ-5; đổi là đổi quyết định, không phải sửa lỗi. |
| `ShellFileOperation` bỏ qua `JobQueue` | Tuỳ chọn có chủ ý của người dùng (A11 chỉ ghi chú vào tài liệu). |
| Một luồng STA cho icon + thumbnail + overlay trong `IconCache` | Đã có thứ tự ưu tiên; chưa có số đo cho thấy là nghẽn. |
| Bộ test tự viết thay vì Catch2 / GoogleTest | Đủ dùng; không liên quan tới các issue ở đây. |
| Mỗi cửa sổ một tiến trình | Quyết định sản phẩm ngày 2026-11-14; A3, A4, A6 sửa các hệ quả của nó thay vì đảo ngược. |
