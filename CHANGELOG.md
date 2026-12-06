# Lịch sử phiên bản

Định dạng theo [Keep a Changelog](https://keepachangelog.com/vi/1.1.0/); số phiên bản theo [SemVer](https://semver.org/lang/vi/) (0.x: còn đang phát triển, chưa hứa giữ tương thích file phiên).
Các phiên bản trước 0.7.0 được đánh số lại theo lịch sử commit.

## [Chưa phát hành]
## [0.10.6] — 2026-12-06
### Thêm
- **macOS: Services "Reveal in ExplorerPlus"** (chuột phải file / thư mục trong Finder › Services): mở thư mục chứa và chọn sẵn mục đó, như *Reveal in Finder*. Gán được phím tắt ở System Settings › Keyboard › Keyboard Shortcuts › Services.
- **macOS: Settings › General › Default folder viewer**: nút *Use ExplorerPlus for Folders* / *Restore Finder* đặt ExplorerPlus làm ứng dụng mở thư mục mặc định (`public.folder`) cho các app gọi macOS mở một thư mục. macOS không cho thay Finder ở *Show / Reveal in Finder*.
- **macOS: Get Info của thư mục hiện dung lượng** (kích thước, dung lượng trên đĩa, số file / thư mục), tính nền nên hộp thoại mở ngay.
### Sửa lỗi
- **macOS: bấm vào thanh địa chỉ không chuyển sang ô nhập.** `makeFirstResponder:` rồi `selectText:` làm field editor kết thúc ngay và ô nhập bị đóng lại tức thì; nay chỉ gọi `selectText:` và bỏ qua thông báo kết thúc giả.

## [0.10.5] — 2026-12-05
### Thêm
- **Ctrl+Z hoàn tác thao tác file**, như File Explorer: di chuyển (cắt-dán, kéo-thả, F6) đưa mục về đúng thư mục và tên cũ (kể cả khi đã chọn *Keep both*); đổi tên trả lại tên cũ; xoá vào Thùng rác khôi phục về chỗ cũ (tạo lại thư mục chứa nếu nó đã bị xoá). Nhớ 32 thao tác gần nhất của mỗi cửa sổ (giới hạn của Explorer từ Windows Vista); bấm nhiều lần thì hoàn tác lần lượt đúng thứ tự. Hoàn tác chạy như mọi thao tác file: có hộp thoại tiến độ khi lâu (nhiều mục, khác ổ), hỏi Replace / Keep both / Skip khi chỗ cũ đã có mục cùng tên, báo lỗi nếu mục đã bị dọn khỏi Thùng rác. Xong thì chọn sẵn các mục vừa trả về. Không hoàn tác: copy, xoá vĩnh viễn, tạo thư mục, và thao tác chạy bằng hộp thoại Windows (những thao tác đó nằm trong lịch sử Ctrl+Z của File Explorer).
- **"Show in folder" chọn sẵn file**: *Show in folder* trong danh sách tải về của Chrome / Edge, *Open containing folder* của Firefox, trình tải torrent… (mọi app gọi `SHOpenFolderAndSelectItems`) giờ mở thư mục trong ExplorerPlus **và chọn đúng file đó**, cuộn tới nó. Trước đây app chỉ nhận được đường dẫn thư mục. Cần bật *Replace default* (Cài đặt → Windows integration) để app khác mở thư mục bằng ExplorerPlus; thư mục đang mở sẵn ở tab hiện tại thì chọn ngay, không mở thêm tab.
### Sửa lỗi
- Xoá (hoặc chuyển đi) mục đang chọn: con trỏ chọn chuyển sang mục còn lại ngay trước nó (không có thì mục ngay sau) thay vì mất, nên phím mũi tên đi tiếp từ đó thay vì nhảy về đầu danh sách.

## [0.10.4] — 2026-12-03
### Thay đổi
- **Win+E thêm tab This PC vào cửa sổ đang mở** (cửa sổ được dùng gần nhất, đưa lên trước, như Explorer có tab) thay vì mở cửa sổ mới. Chưa có cửa sổ nào thì mở cửa sổ như cũ. Mở app từ Start / taskbar vẫn mở cửa sổ mới. Khoá registry Win+E đã bật ở bản trước được ghi lại tự động lúc mở app; agent nền đang chạy bản cũ cần đăng nhập lại (hoặc tắt / bật Win+E trong Cài đặt) để nhận cách mới.
### Sửa lỗi
- Tìm nhanh (Ctrl+F): icon không còn to tràn sang dòng bên cạnh khi màn hình chứa cửa sổ có tỉ lệ khác màn hình chính (vd. màn hình chính 150%, cửa sổ ở màn hình 100%). Cỡ icon của Shell theo DPI của màn hình chính; giờ icon được co giãn cho vừa ô.

## [0.10.3] — 2026-12-02
### Thay đổi
- **Mở thư mục từ ngoài app không còn sinh thêm cửa sổ.** Bấm thư mục ở desktop, Explorer, app khác hoặc jump list khi đã có cửa sổ ExplorerPlus: thư mục mở thành tab mới trong cửa sổ được dùng gần nhất (đã có tab của thư mục đó thì chuyển sang tab đó), cửa sổ được đưa lên trước. Chưa có cửa sổ nào thì mở như cũ. Win+E, tách tab, workspace ở cửa sổ mới vẫn mở cửa sổ mới. Cửa sổ đang mở hộp thoại modal, đang chạy nền hoặc của exe khác (bản dev / portable / bản cài) không nhận tab.
- Hộp thoại tiến độ copy / di chuyển / xoá: tên thư mục nguồn và đích có màu liên kết (gạch chân khi rê chuột). Bấm để mở thư mục ở tab mới; chuột phải: *Open folder* / *Copy path*. Thiếu chỗ thì tên dài bị rút gọn "…", chữ "from" / "to" luôn hiện đủ.
- Thanh tab không đủ chỗ cho mọi tab: thêm nút **‹** ở đầu và **›** ở cuối đoạn tab đang hiện. Mỗi lần bấm dời đoạn đó một tab (bấm liên tiếp cũng tính từng lần), không đổi tab đang mở. Tab đang mở được phép bị cuộn khuất; khi đó mũi tên phía nó có màu nhấn. Chuyển sang tab khác (bấm, Ctrl+Tab, tab mới, chọn từ "N ⌄") thì thanh tab lại cuộn tới tab đang mở. Đã tới đầu / cuối thì nút tương ứng mờ đi.

## [0.10.2] — 2026-11-30

### Sửa lỗi

- **Clipboard có rất nhiều file không còn làm app treo.** Danh sách đường dẫn của `CF_HDROP` được đọc bằng một lượt quét thay vì `DragQueryFileW` theo chỉ số — API đó phải quét lại từ đầu cho mỗi mục, nên chi phí tăng theo bình phương số mục. Đo trên thư mục 102.000 mục: 251 giây → 18 ms. Trước đây app bị treo (Windows báo "Not Responding") mỗi khi Ctrl+C / Ctrl+X một tuyển chọn lớn, dán, kéo-thả, **và cả khi một app khác copy nhiều file** vì `WM_CLIPBOARDUPDATE` cũng đọc danh sách này. Hàm đọc mới chỉ đọc trong phạm vi `GlobalSize`, chịu được khối thiếu dấu kết thúc hoặc `pFiles` sai, và vẫn nhận `CF_HDROP` dạng ANSI của app cũ.
- Dấu mờ của mục bị cắt: clipboard dạng "copy" không còn đọc danh sách đường dẫn, vì không có mục nào cần vẽ mờ.

### Thay đổi

- Nút **Làm mới** chuyển vào trong ô địa chỉ, sát mép phải như Explorer; ô tìm kiếm của panel nằm ngay sau ô địa chỉ. Panel quá hẹp thì bỏ nút (F5 và menu chuột phải vẫn làm mới).

## [0.10.1] — 2026-11-30

### Thay đổi
- Sidebar xếp điện thoại (Phone Link), OneDrive... giống khung điều hướng của Explorer: ở cấp cao nhất, cùng cấp với This PC, theo `SortOrderIndex` (điện thoại đứng trên This PC), với icon Explorer dùng. Chỉ hiện mục Explorer cũng hiện (đăng ký trong `Desktop\NameSpace` và đang ghim — `System.IsPinnedToNameSpaceTree`); sync root không đăng ký mục nào (ví dụ hai thư mục ownCloud) không còn hiện. Ổ mạng chưa nối lại và network location vẫn nằm trong This PC.

## [0.10.0] — 2026-11-30

### Thêm
- Cây **This PC** của sidebar hiện thêm thư mục đồng bộ cloud và điện thoại (Phone Link / CrossDevice, OneDrive, Google Drive chế độ Mirror, Dropbox, ownCloud…), ổ mạng đã nhớ nhưng chưa nối lại và *network location* trỏ tới share. Bấm vào ổ mạng có dấu X đỏ thì app nối lại như Explorer (hỏi mật khẩu nếu cần) rồi mở ổ đó.
- Tab chờ ổ chậm: sau 250 ms mới hiện "⋯" và thanh chạy (SSD không bị nháy); sau 2 giây hiện dòng "Waiting for … to respond" kèm nút **Cancel** (hoặc Esc). Mở thư mục thất bại thì dòng báo lỗi có thêm nút **Try again**.

### Thay đổi
- I/O nền xếp hàng theo **vùng I/O** (`IFileSystem::IoDomain`): mỗi ổ, mỗi share, mỗi thư mục đồng bộ cloud là một vùng riêng. Liệt kê thư mục, icon / thumbnail, xem trước, mở file, cây sidebar đều theo vùng, nên điện thoại chậm hay share chết chỉ làm chậm chính nó. Pool I/O của `VirtualFS` tạo thêm luồng khi luồng cũ kẹt trong lời gọi OS (trần 32 luồng). Việc đã huỷ không còn phải xếp hàng sau việc đang kẹt. Vùng có mọi chỗ bị kẹt quá 15 giây chuyển sang *Unresponsive* và trả lỗi ngay, tới khi các việc kẹt trả về.
- Copy tới ổ mạng, share hoặc thư mục đồng bộ cloud ghi vào `<tên>.eptmp` rồi mới đổi tên. File tạm được ghi vào nhật ký `staging/<pid>.txt` trong thư mục dữ liệu; lần mở app sau dọn file tạm của những tiến trình đã kết thúc.
- File placeholder của cloud / điện thoại (`EntryFlag_Offline`): thumbnail chỉ lấy từ cache, panel xem trước và tìm theo nội dung không đọc nội dung (đọc sẽ tải cả file về).
- Danh sách ổ không còn chạm ổ mạng. Dung lượng ổ mạng được hỏi riêng trên vùng của ổ đó. Hộp thoại trùng tên và cửa sổ Tìm kiếm không còn đọc share trên UI thread.

## [0.9.0] — 2026-11-30

### Thêm
- **Ô tìm kiếm của panel** (Windows và macOS), ngay sau nút Làm mới trên hàng điều hướng: gõ là kết quả hiện thay cho danh sách thư mục (Tên, Thư mục, Kích thước, Ngày sửa), không cần mở cửa sổ riêng. Mọi từ phải có trong tên, không phân biệt hoa thường và dấu; chữ Hàn / Nhật / Trung không bị bỏ dấu sai (`が` khác `か`, `하` không khớp nửa âm tiết `한`). Mặc định tìm 3 cấp thư mục con, đổi được tới mọi cấp (`searchDepth=` trong `settings.txt`); không đi vào shortcut, junction, symlink, bundle macOS. Lọc theo thư mục hoặc theo đuôi file. Mở, mở thư mục chứa, kéo-thả, copy / cắt / xoá, chuyển sang panel kia và menu chuột phải dùng được trên kết quả.
- Cài đặt → thẻ **About**: phiên bản, ngày build và commit hash (kèm ngày commit) của đúng bản exe đang chạy, cùng nút *Copy details* để dán vào báo lỗi. Hash có hậu tố `-dirty` nếu build khi mã nguồn còn thay đổi chưa commit, và là `unknown` khi build ngoài repo git. Ba thông tin này được sinh vào `BuildInfo.h` ở mỗi lần build (`cmake/BuildInfo.cmake`); số phiên bản vẫn lấy từ `project(… VERSION …)`.
- **Phát video và ảnh động ngay trong panel xem trước**: video (MP4, MOV, WMV, AVI, MKV, WebM…) và GIF / WebP động hiện thumbnail kèm nút ▶, chỉ bấm mới phát (chọn file không tốn thêm gì). Video giải mã bằng GPU qua Media Foundation, có tạm dừng, thanh tua, thời gian, tắt tiếng; ảnh động phát vòng, có tạm dừng. Đổi mục chọn hoặc đóng panel thì dừng. Định dạng video phụ thuộc codec của Windows (HEVC, AV1… có thể cần extension từ Microsoft Store).
- **Tìm nhanh (Ctrl+F)** kiểu Spotlight: khung nổi phía trên cửa sổ, ô trống liệt kê các file hay dùng nhất (file đã mở từ app, lưu ở `usage.txt`, xếp theo số lần mở và độ gần đây); gõ chữ thì lọc file / thư mục hay dùng và duyệt thư mục của tab hiện tại. Mọi từ phải có trong tên, không phân biệt hoa thường và dấu (`bao cao` khớp `Báo cáo`). Enter mở, Ctrl+Enter mở thư mục chứa và chọn sẵn, Shift+Del bỏ khỏi danh sách, F3 chuyển sang Tìm kiếm đầy đủ (điền sẵn tên). Cửa sổ Tìm kiếm đầy đủ chuyển sang F3 / Ctrl+E.
- **Bản portable giữ dữ liệu cạnh exe**: đặt file `ExplorerPlus.datadir` cạnh `ExplorerPlus.exe` (trống = dữ liệu nằm ngay thư mục exe, hoặc dòng đầu là đường dẫn tuyệt đối / tương đối so với exe). `EXPLORERPLUS_DATA_DIR` vẫn ưu tiên hơn.
- Menu gọn của **ổ USB** (USB flash, ổ cứng / SSD gắn ngoài, đầu đọc thẻ USB; ở sidebar và trong This PC): **Eject** gỡ thiết bị an toàn như *Safely Remove Hardware*, kể cả ổ cứng USB mà Windows coi là ổ cố định; **Format…** mở hộp thoại Format của Windows. Trước khi gỡ / format, tab đang ở trong ổ chuyển về This PC để app không giữ ổ; ổ đang bị chương trình khác dùng thì báo lỗi rõ. Ổ hệ thống không có hai mục này.
- Hướng dẫn build Core trên macOS (Apple Silicon) và trang tình trạng tương thích nền tảng: `GUIDE/compatibility/`.
- **Kiểu sắp xếp nhớ theo từng thư mục**: bấm tiêu đề cột là lưu cho riêng thư mục đó (file `folders.txt`, dùng chung mọi cửa sổ), lần sau mở lại đúng thứ tự ngay từ lần vẽ đầu; thư mục chưa đổi gì vẫn theo mặc định (Tên tăng, thư mục trước) như Explorer. Danh sách là cache 500 thư mục: thư mục được ghi nhận từ lần đầu mở, khi đầy thì giữ lại Quick access + thư mục đã ghim trước, rồi tới các thư mục hay dùng / dùng gần đây nhất.
- Thả được file **kéo từ WinRAR, 7-Zip** (và đính kèm mail, ảnh từ trình duyệt) vào panel, tab, ô địa chỉ hay thư mục trong danh sách. Những nguồn này chỉ dựng nội dung lúc thả nên app không đọc được đường dẫn: app xác định thư mục nhận rồi giao cho `IDropTarget` của chính thư mục đó, tiến trình và xử lý trùng tên là của Windows (không đi qua hàng đợi job của app).
- Mục vừa **Ctrl+X (cắt)** được vẽ mờ như File Explorer, kể cả khi cắt từ Explorer; Esc hoặc clipboard đổi thì hết mờ.
- Menu chuột phải một file nén: **Extract** với menu con *Extract to "tên\\"* (thư mục con cạnh file nén, tên = tên file bỏ đuôi — `.tar.gz` / `.tgz` bỏ cả hai) và *Extract here* (ngay thư mục đang chứa). Giải nén bằng chính Windows: mở file nén như một thư mục rồi copy nội dung bằng `IFileOperation`, nên tiến trình / trùng tên / xin quyền quản trị đều là hộp thoại của Windows và chạy nền (`.zip`, `.cab` trên mọi bản Windows; `.7z`, `.rar`, `.tar.*` từ Windows 11 23H2 — dạng Windows không mở được thì báo lỗi rõ). Có ở menu gọn, menu Explorer đầy đủ và menu sidebar; tắt được ở Cài đặt → Menu.
- Menu gọn có **menu con** (mũi tên › ở mép phải): mở bằng cách rê chuột, bấm, Enter hoặc →; Esc / ← / rê chuột về menu cha chỉ đóng menu con; bấm ra ngoài đóng cả hai.
- Menu chuột phải (kiểu gọn): **Compress to ZIP file** — nén các mục đang chọn thành file .zip cạnh chúng bằng engine zip của Windows (như *Send to → Compressed (zipped) folder*): tên theo mục đầu tiên, Windows tự hiện tiến trình.
- Đóng gói: `tools/package.ps1` build Release và tạo bản zip portable, cùng bộ cài Inno Setup (`tools/installer/ExplorerPlus.iss`) nếu có ISCC. Exe link CRT tĩnh (không cần VC++ Redistributable), có VERSIONINFO. Tham số `--unregister` gỡ mọi tích hợp Windows (dùng khi gỡ cài đặt).
- Nút **"N ⌄"** cuối thanh tab: danh sách mọi tab của panel (tab đang mở có vạch nhấn, chữ mờ là thư mục cha), mỗi tab có nút ✕ (cũng: chuột giữa, Delete) — đóng mà menu vẫn mở; *Close all except current tab*, *Close all tabs*. Số màu nhấn = có tab đang bị ẩn vì thiếu chỗ.
- Xem trước văn bản: chọn bằng chuột (kéo, Shift+bấm, nháy đúp chọn từ), Ctrl+C / Ctrl+A, menu chuột phải (Copy, Select all, Copy all text), cuộn bằng con lăn. File lớn: chỉ đọc phần đầu (32 KB / 400 dòng) và ghi rõ "Showing the beginning of the file".
- Xem trước SVG bằng Direct2D khi Windows không có thumbnail cho SVG.
- Chọn nhiều mục bằng cách kéo khung từ chỗ trống của danh sách (Ctrl: đảo trạng thái, Shift: thêm vào); kéo ra ngoài thì tự cuộn. Ở chế độ Chi tiết, phần trống bên phải các cột cũng là chỗ trống.
- Như Explorer: bấm vào phần trống của một hàng (ngoài icon + tên — ví dụ cột ngày, loại, kích thước) thì nhả chuột = chọn hàng đó, còn kéo = khung chọn; bấm vào icon / tên thì vẫn chọn ngay và kéo là kéo-thả file (Chi tiết, Danh sách, Biểu tượng nhỏ).

### Đổi
- **Tìm nhanh (Ctrl+F)** chỉ lọc file / thư mục hay dùng và mục Gần đây, không duyệt thư mục hiện tại nữa (đã có ô tìm kiếm của panel).
- Windows: panel xem trước bắt đầu dưới hàng điều hướng; hàng điều hướng của panel sát nó kéo dài tới mép phải cửa sổ, nên ô địa chỉ và ô tìm kiếm không bị đẩy hẹp.
- Mã nguồn: `MainWindow.cpp` (4.851 dòng) tách thành các file theo chủ đề (`MainWindowInput`, `Commands`, `Tabs`, `DragDrop`, `Menus`, `Preview`, `Settings`, `Search`), xem `docs/ARCHITECTURE.md` §11.1.
- Tài liệu: README tách thành `GUIDE/FEATURES.md` (tính năng, cách dùng), `GUIDE/DEVELOPMENT.md` (phát triển, build, cài đặt), `GUIDE/VERSION.md` (thông tin phiên bản); `Huong_Dan_Kien_Truc_Dual_Native.md` chuyển vào `GUIDE/compatibility/`.
- Chế độ Chi tiết: khung chọn / hover của một hàng rộng đúng bằng cụm cột đang hiện, nên chữ ở cột cuối không còn dính mép phải của khung và khung phủ đúng phần bấm được của hàng.
- Kiểu sắp xếp không còn theo tab: đi tới thư mục khác là lấy kiểu sắp xếp của thư mục đó (xem phần Thêm).
- Shortcut (`.lnk`) luôn hiện tên không có đuôi trong danh sách, kể cả khi đang bật *File name extensions* — như Explorer. Các loại file khác vẫn theo công tắc đó.
- Mở thư mục "ở tab mới" (chuột giữa, menu, tìm kiếm, dòng lệnh) mà đã có tab mở đúng thư mục đó → chuyển sang tab đó thay vì tạo tab trùng. Nút +, Ctrl+T, *Duplicate tab* vẫn luôn tạo tab mới.
- Tiêu đề tab của ổ đĩa có cả nhãn ổ ("DATA (D:)"); tab mở lần đầu thất bại vẫn hiện tên thư mục thay vì "…".
- Tab co lại tới ~112 DIP; hết chỗ thì chỉ hiện một đoạn tab liên tiếp chứa tab đang mở. Nút "N ⌄" nằm sát cụm nút 💾 / ◫ bên phải (panel trái khi có hai panel: cuối thanh tab của nó).
- Theo dõi thay đổi thư mục: các tab cùng thư mục dùng chung một lần theo dõi của hệ thống và một lần liệt kê lại; tab nền (không phải tab đang mở của panel) tạm dừng — chỉ đánh dấu "cũ", làm mới một lần khi được mở lại.

### Sửa
- macOS: ẩn sidebar / panel xem trước không còn để lại vạch dọc mờ trên danh sách, và panel xem trước không tự hiện lại khi kéo trúng divider của nó. Trên macOS 15, divider của `NSSplitView` là một layer riêng không cập nhật khi subview chỉ bị `hidden`; giờ panel tắt được gỡ hẳn khỏi split view.
- Menu gọn: **Open with…** báo "isn't available here" với loại file đã có ứng dụng gợi ý (menu Shell chỉ có menu con "Open with" dựng lười, không có verb `openas`). Giờ mở thẳng hộp thoại *Open with* của Windows (`SHOpenWithDialog`).
- Win+E: sau khi khoá máy / đăng xuất rồi đăng nhập lại, gõ phím E bình thường cũng mở ExplorerPlus cho tới khi bấm phím Windows một lần. Agent nền tự nhớ trạng thái phím Windows nên bị kẹt khi lỡ sự kiện nhả phím; giờ đọc trạng thái phím từ hệ thống.
- Test Core build ngoài Windows: hai test khoá lane của JobQueue chỉ qua trên Windows (dựa vào việc `sleep_for` làm tròn lên ~15,6ms), và cảnh báo `-Wunused-function` của GCC / clang trong `JobQueue.cpp`.
- Kéo file từ cửa sổ WinRAR thả vào app báo "không tìm thấy đường dẫn": WinRAR chỉ đưa tên trần (`a.txt`) lúc bắt đầu kéo, tới lúc thả mới giải nén vào `%TEMP%\Rar$DRa…` và đưa đường dẫn đầy đủ. App giờ đọc lại danh sách file lúc thả (và luôn copy, không move bản tạm của nguồn).
- Menu con của menu gọn (*Extract*) chỉ chớp rồi tắt: menu con coi con trỏ còn nằm trên mục cha là "rê về menu cha" nên đóng ngay. Giờ chỉ đóng khi chuột sang mục khác của menu cha; bấm lại mục cha cũng không đóng menu con.
- Hộp thoại trùng tên (*Replace / Keep both / Skip*) nằm đè lên hộp thoại tiến độ: cả hai đều căn giữa cửa sổ chính nên che nhau. Giờ hộp thoại trùng tên xếp phía trên hộp thoại tiến độ (và ngược lại nếu hộp thoại tiến độ hiện sau), không đủ chỗ trên màn hình thì giữ nguyên.

## [0.8.0] — 2026-11-16

### Đổi
- **Đổi tên ứng dụng thành ExplorerPlus** (trước đây: Dual File Manager / DualNativeFileManager): tên hiển thị, file `ExplorerPlus.exe`, thư mục dữ liệu `%APPDATA%\ExplorerPlus`, verb registry `ExplorerPlus` ("Open with ExplorerPlus"), khoá Run `ExplorerPlus.WinE`, tên lớp cửa sổ và thông điệp giữa các cửa sổ.

### Chuyển dữ liệu
- Lần đầu chạy, ExplorerPlus tự copy `session.txt`, `workspaces.txt` từ `%APPDATA%\DualNativeFileManager` (nếu chưa có thư mục mới), gỡ menu chuột phải / "Replace default" / Win+E đăng ký dưới tên cũ rồi bật lại đúng các tuỳ chọn đó với tên mới (dừng luôn tiến trình bắt Win+E cũ). Thư mục dữ liệu cũ được giữ nguyên.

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
