# Plan: UI vòng 3 (Windows)

> Trạng thái: **đã code xong mục 0–8** (2026-11-13). Build sạch, 76 test pass. Các mục trong "Kiểm tra" có đánh dấu bằng tay vẫn cần người thử (kéo-thả, menu, tooltip, con trỏ).
> Khác plan: không lưu `draggingPaths_` (việc chặn thả vào chính nó đã dựa trên đường dẫn trong data object); toolbar xếp liền từ trái sang, có vạch ngăn giữa các nhóm; thả được cả lên đoạn của ô địa chỉ.
> Đọc trước: [docs/ARCHITECTURE.md](../ARCHITECTURE.md), nhất là §4 (luồng), §7.1 (platform Win32), §11.1 (UI Windows).

## Yêu cầu gốc

1. Kéo-thả file giữa các panel và với Explorer.
2. Cho phép đổi độ rộng panel xem trước.
3. Toolbar chỉ dùng icon, không cần chữ.
4. Thanh tiêu đề chỉ hiện icon của app; rê chuột vào mới hiện tên app (tooltip).
5. Chuột phải nút Back/Forward đang hiện 2 cột → chỉ hiện tên thư mục hoặc tên ổ đĩa, không cần đường dẫn đầy đủ.
6. Ô địa chỉ giống Explorer: chia đoạn bấm được; copy và sửa trực tiếp được.
7. Các mục bấm một lần ở sidebar → con trỏ hình bàn tay (pointer).
8. Sidebar có Truy cập nhanh, Đã ghim, Gần đây (mặc định thu gọn); bấm tiêu đề mục để thu gọn/mở rộng.

## Trạng thái code lúc bàn giao

- Build sạch (MSVC /W4, không warning). 76 test pass: 51 core + 25 platform.
- Không có thay đổi dở dang nào ngoài mục 0 dưới đây.

### Mục 0 — đã xong: danh sách "Gần đây" ở tầng platform

| File | Thay đổi |
|---|---|
| `src/core/ports/IEnvironment.h` | `KnownPlace` có thêm `bool directory`; thêm `virtual std::vector<KnownPlace> RecentItems(size_t maxCount) const = 0;` |
| `src/platform/win32/Win32Environment.{h,cpp}` | Đọc các `.lnk` trong `FOLDERID_Recent`, mới nhất trước. `IShellLinkW::GetPath(SLGP_RAWPATH)`, không resolve. Chỉ lấy ổ cố định, bỏ mục không còn tồn tại, bỏ trùng. |
| `tests/platform/win32/Win32MiscTest.cpp` | Test `Win32Environment_RecentItems` (trên máy dev trả về 15 mục) |

UI chưa dùng hàm này; xem mục 8.

---

## Bản đồ code UI cần đụng tới

| File | Vai trò |
|---|---|
| `src/ui/win32/MainWindow.h` | `HitKind`, `PaneLayout`, `SidebarItem`, state của cửa sổ |
| `src/ui/win32/MainWindowPaint.cpp` | `ComputeLayout`, `LayoutToolbar`, `LayoutItems`, các hàm `Paint*`, `HitTest`, `PaintTooltip` |
| `src/ui/win32/MainWindow.cpp` | Window proc, `OnNcHitTest`, chuột/phím, `OnSetCursor`, các lệnh, menu |
| `src/ui/win32/ShellIntegration.{h,cpp}` | Menu Shell, clipboard `CF_HDROP` → nơi đặt code kéo-thả |
| `src/ui/win32/Session.{h,cpp}` | Lưu thiết lập; mỗi mục mới cần lưu thì thêm khoá `key=value` |
| `src/ui/win32/D2DRenderer.h` | `TextStyle`, `Glyph::*` (mã Segoe Fluent Icons / MDL2), `MeasureText`, `PushClip` |
| `CMakeLists.txt` | `UI_SOURCES` (thêm `.rc` và file mới) |

Quy ước đang dùng:
- Toạ độ trong UI là **DIP**; đổi sang pixel bằng `ToPx` / `Px()`.
- Mọi I/O (liệt kê thư mục, Shell, file) chạy trên `runner_` hoặc luồng nền; kết quả gửi về UI thread qua `host_.PostToUI`.
- Hover: `HitTest` → `hover_` → `SetHover`. Bấm chuột: `OnLButtonDown` rẽ nhánh theo `HitKind`.
- Đổi trạng thái trong `TabManager` thì không cần gọi vẽ lại; core tự gọi `RequestRender`.

---

## Mục 1 — Kéo-thả (OLE)

### File mới: `src/ui/win32/DragDrop.{h,cpp}`

```cpp
// Lấy danh sách đường dẫn từ data object (CF_HDROP). Rỗng nếu không phải file.
std::vector<Path> PathsFromDataObject(IDataObject* data);

// Kéo các mục (cùng thư mục cha) ra ngoài. Chặn tới khi thả (vòng lặp modal của OLE).
HRESULT StartFileDrag(HWND hwnd, const std::vector<Path>& items, DWORD allowedEffects, DWORD* effect);

class DropTarget final : public IDropTarget {   // tự đếm tham chiếu (AddRef/Release)
public:
    struct Callbacks {
        // pt: toạ độ màn hình. Trả về hiệu ứng (DROPEFFECT_*) cho con trỏ.
        std::function<DWORD(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths)> over;
        std::function<void()> leave;
        std::function<DWORD(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths)> drop;
    };
    ...
};
```

**`StartFileDrag`:**
- Lấy PIDL của từng mục bằng `SHParseDisplayName(ToShellPath(p))`.
- PIDL cha = `ILClone(first)` rồi `ILRemoveLastID`; PIDL con của từng mục = `ILFindLastID`.
- Tạo data object bằng `SHCreateDataObject(parent, n, children, nullptr, IID_PPV_ARGS(&data))`.
- Gọi `SHDoDragDrop(hwnd, data, nullptr, allowed, effect)`. Hàm này tự lo drop source và ảnh kéo.
- Giải phóng PIDL bằng `CoTaskMemFree` / `ILFree`.

**`DropTarget`:**
- `DragEnter`: đọc đường dẫn từ data object một lần rồi giữ lại cho cả lần kéo.
- Dùng `CLSID_DragDropHelper` (`IDropTargetHelper`) để ảnh kéo hiện ra khi đi ngang cửa sổ app. Gọi helper trong `DragEnter`, `DragOver`, `DragLeave` và `Drop`.

**Đăng ký:**
- `RegisterDragDrop(hwnd_, target)` ở `OnCreated` (OLE đã được khởi tạo trong `WinMain`).
- `RevokeDragDrop(hwnd_)` ở đầu `OnDestroy`, trước khi giải phóng `tabs_`/`jobs_`.

### Nơi thả (`MainWindow::DropTargetAt(x, y)` → thư mục đích + phần cần tô sáng)

| Vị trí con trỏ | Thư mục đích |
|---|---|
| Mục là thư mục (`HitKind::Item`, `IsDirectory`) | Chính thư mục đó; tô sáng mục |
| Vùng khác của danh sách / panel (`ListEmpty`, `Pane`, `Item` là file) | `currentPath` của tab đang mở ở panel đó |
| Tab trên thanh tiêu đề | `currentPath` của tab đó |
| Sidebar: thư mục quen thuộc, thư mục ghim, ổ đĩa, mục Gần đây là thư mục | Đường dẫn của mục đó |
| Chỗ khác (toolbar, preview…) | Không cho thả |

Thêm `std::optional<Hit> dropHover_` để tô sáng nơi thả. Khi vẽ, ưu tiên `dropHover_` hơn `hover_`.

### Chọn hiệu ứng (giống Explorer)

- Giữ **Ctrl** → COPY. Giữ **Shift** → MOVE. Giữ **Alt** → COPY (chưa hỗ trợ tạo shortcut).
- Không giữ phím nào: cùng ổ (so sánh root theo `PathRootLength`, không phân biệt hoa/thường) → MOVE; khác ổ → COPY.
- Nếu hiệu ứng chọn được không nằm trong `allowed` → thử COPY, rồi MOVE, không được thì NONE.
- Trả **NONE** nếu đích trùng một trong các nguồn hoặc nằm trong cây con của một nguồn.
- Trả **NONE** nếu là MOVE và mọi nguồn đã ở sẵn trong thư mục đích. COPY vào cùng thư mục thì vẫn cho phép; JobQueue tự đặt tên `(2)`.

### Thả

- COPY: `SubmitJob(JobType::Copy, paths, dir)`, trả `DROPEFFECT_COPY`.
- MOVE: `SubmitJob(JobType::Move, paths, dir)`, nhưng **trả `DROPEFFECT_NONE`**. Đây là "optimized move": app tự di chuyển, nên nguồn (vd. Explorer) không được tự xoá file gốc. Nếu trả MOVE, Explorer có thể xoá file gốc trước khi job copy xong.
- Xung đột tên khi thả đi qua hộp thoại xung đột sẵn có của JobQueue.

### Bắt đầu kéo (trong `MainWindow`)

- **`OnLButtonDown`** trên `Item`: ghi `dragCandidate_ = {pane, index, x, y, deferSelect}`.
  - Nếu mục đã được chọn sẵn và không giữ Ctrl/Shift: **chưa đổi vùng chọn** (`deferSelect = true`), để còn kéo được cả nhóm đang chọn.
- **`OnMouseMove`**: nếu đang giữ chuột trái và đã đi xa hơn `GetSystemMetricsForDpi(SM_CXDRAG/SM_CYDRAG)` thì gọi `BeginDrag()`:
  - Lưu `draggingPaths_ = SelectedPaths(tab)` để tự chặn việc thả vào chính nó.
  - Gọi `StartFileDrag(..., DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK)`.
  - Khi trả về: xoá `draggingPaths_` và `dropHover_`, rồi vẽ lại.
  - **Không tự xoá file nguồn** dù hiệu ứng trả về là MOVE. Explorer tự di chuyển khi thả vào thư mục.
- **`OnLButtonUp`**: nếu còn `dragCandidate_` mà chưa kéo, và `deferSelect` → `SelectRow(pane, index, false, false)`. Sau đó xoá `dragCandidate_`.

### Kiểm tra (bằng tay; OLE không có test tự động dễ làm)

- [ ] Kéo 1 file từ panel trái sang panel phải (khác thư mục, cùng ổ) → di chuyển; danh sách hai bên tự cập nhật nhờ watcher.
- [ ] Giữ Ctrl khi thả → copy.
- [ ] Kéo sang ổ khác → copy.
- [ ] Kéo nhiều mục đang chọn (bấm vào một mục đã chọn rồi kéo) → kéo cả nhóm.
- [ ] Kéo từ Explorer vào app (thả vào danh sách, vào một thư mục con, vào tab, vào sidebar).
- [ ] Kéo từ app ra Explorer và ra Desktop.
- [ ] Kéo thư mục vào chính nó hoặc thư mục con của nó → con trỏ "cấm".
- [ ] Ảnh kéo hiện đúng khi đi qua cửa sổ app.

---

## Mục 2 — Đổi độ rộng panel xem trước

- State: `float previewWidth_ = 300;` và `std::optional<{float startX, startWidth}> previewDrag_`.
- Trong `ComputeLayout`, thay `kPreviewW` bằng `std::clamp(previewWidth_, 200.f, w * 0.6f)`.
- Thêm `HitKind::PreviewSplitter`: vùng ±4 DIP quanh `previewArea_.left`. Phải kiểm tra **trước** vùng panel và vùng preview trong `HitTest`.
- Kéo: `OnLButtonDown` → `SetCapture`. `OnMouseMove` → `previewWidth_ = startWidth - (x - startX)`. `OnLButtonUp` → `ReleaseCapture`.
- `OnSetCursor`: hiện `IDC_SIZEWE` khi đang rê lên splitter hoặc đang kéo (giống `HeaderDivider`).
- Nháy đúp splitter → về 300.
- Lưu trong phiên: khoá `previewWidth=`.
- Kiểm tra: kéo hẹp/rộng, giá trị bị kẹp ở min/max, đóng mở lại app vẫn giữ độ rộng.

---

## Mục 3 — Toolbar chỉ icon

Trong `LayoutToolbar` (MainWindowPaint.cpp):
- Mọi nút `label = L""`, rộng 36 DIP.
- Nút Kiểu xem: icon của kiểu đang chọn + `Glyph::ChevronDown`, rộng khoảng 52.
- Tooltip đầy đủ cho mọi nút, kèm phím tắt và trạng thái. Ví dụ "Thư mục mới (F7)", "Kiểu xem: Chi tiết", "Hiện đuôi file: bật", "Panel xem trước (Alt+P)".
- Kẻ một vạch dọc mờ giữa nhóm thao tác file và nhóm cách xem.
- `PaintTooltip` đang chỉ hiện tooltip cho nút không có chữ; nay mọi nút đều không có chữ nên tự áp dụng.

Glyph gợi ý cho từng kiểu xem (thêm vào `Glyph`):

| Kiểu xem | Mã |
|---|---|
| Chi tiết | `E8FD` |
| Danh sách | `EA37` |
| Biểu tượng nhỏ | `E80A` |
| Biểu tượng lớn | `E8B9` (hoặc `E91B`) |

Kiểm tra trên cả Windows 10 (MDL2) lẫn Windows 11 (Fluent).

---

## Mục 4 — Thanh tiêu đề: icon app và tooltip

### Icon app

- Tạo `src/ui/win32/app.ico`, nhiều cỡ (16, 20, 24, 32, 40, 48, 64, 256), entry PNG 32-bit. Có thể sinh bằng PowerShell `System.Drawing`.
- Hình gợi ý: ô vuông bo góc nền xanh `#1F6FEB`, bên trong là khung trắng bo góc chia đôi bởi một vạch dọc (ý "hai panel").
- Tạo `src/ui/win32/app.rc` với nội dung `1 ICON "app.ico"`. Thêm file này vào `UI_SOURCES`, và gọi `enable_language(RC)` trong nhánh `WIN32` của CMake.
- `WNDCLASSEXW`: đặt `hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1))`. Đặt thêm `hIconSm` (cỡ 16 theo DPI) bằng `LoadImageW`.

### Vẽ trên thanh tiêu đề

- Bỏ dòng chữ "Dual File Manager" ở `PaintTitleBar`.
- Thêm `D2D1_RECT_F appIcon_` = (12, 10, 32, 30). Vẽ icon bằng hình D2D đơn giản giống file `.ico`, hoặc nạp HICON rồi đổi sang `Bitmap` (đưa hàm `IconToBitmap` từ `Win32IconProvider.cpp` ra `Win32Util` để dùng chung).
- Thêm `HitKind::AppIcon`. Trong `OnNcHitTest` trả `HTSYSMENU`: bấm mở menu hệ thống, nháy đúp để đóng, đúng hành vi chuẩn Windows.
- Rê chuột lên icon: `WM_NCMOUSEMOVE` đã gọi `HitTest` → `hover_.kind == AppIcon` → `PaintTooltip` hiện "Dual File Manager".
- Sửa `stripLeft` của panel trái thành `max(panesLeft + 6, appIcon_.right + 8)`. Nếu không, khi ẩn sidebar thì tab sẽ đè lên icon.

### Tooltip chung

Nên đổi `PaintTooltip` thành `std::optional<std::pair<D2D1_RECT_F, std::wstring>> TooltipFor(const Hit&)`. Dùng cho toolbar, icon app và các nút ← → ↑ ⟳ ("Quay lại (Alt+←)"...). Kẹp vị trí tooltip để không tràn mép phải cửa sổ.

---

## Mục 5 — Menu lịch sử: chỉ hiện tên

Trong `MainWindow::ShowHistoryMenu`, bỏ `L"\t" + DisplayPath(p)`. Nhãn là:
- Thư mục gốc của ổ đĩa: `displayName` khớp trong `drives_` (vd "Local Disk (C:)"); nếu không có thì "C:\".
- Thư mục thường: `TabTitle(p)` (tên thư mục).
- Thêm icon thư mục vào mục menu (`MENUITEMINFO::hbmpItem`) nếu muốn giống Explorer. Không bắt buộc.

Kiểm tra: lịch sử có nhiều thư mục trùng tên ở các nơi khác nhau vẫn chọn đúng bước nhảy. Menu trả về `steps`, không dựa vào tên nên không bị lẫn.

---

## Mục 6 — Ô địa chỉ kiểu Explorer

### Bố cục (trong `PaneLayout`, tính ở `ComputeLayout`)

```cpp
struct Crumb { Path path; std::wstring label; D2D1_RECT_F rect, chevron; };
std::vector<Crumb> crumbs;          // chỉ các đoạn đang hiển thị
std::vector<Crumb> hiddenCrumbs;    // các đoạn đầu bị ẩn khi thiếu chỗ
D2D1_RECT_F crumbOverflow{}, pathIcon{};
```

- Thứ tự từ trái sang: icon thư mục (16px) → các đoạn → vùng trống.
- **Đoạn gốc**: ổ đĩa → `displayName` trong `drives_` hoặc "C:\"; UNC → "\\server\share". Các đoạn sau là tên từng thư mục.
- **Độ rộng một đoạn** = `MeasureText(label) + 16`, cộng nút › rộng 18 sau mỗi đoạn (kể cả đoạn cuối, giống Explorer).
- **Thiếu chỗ**: ẩn dần các đoạn đầu (luôn giữ đoạn cuối) và hiện nút « ở đầu.

### Tương tác

| Thao tác | Kết quả |
|---|---|
| Bấm một đoạn (`HitKind::Crumb`) | `Navigate` tới đoạn đó (bỏ qua nếu là thư mục hiện tại) |
| Bấm › (`HitKind::CrumbChevron`) | Menu các thư mục con của đoạn đó (xem dưới) |
| Bấm « (`HitKind::CrumbOverflow`) | Menu các đoạn bị ẩn |
| Bấm vùng trống (`HitKind::PathBar`), F4, Ctrl+L, **Alt+D** | `BeginEditPath`: ô sửa thật, toàn bộ đường dẫn được bôi đen sẵn, Ctrl+C/Ctrl+V dùng được |
| Chuột phải ô địa chỉ | Menu: "Sao chép địa chỉ" (`CF_UNICODETEXT`, dạng `C:\...`), "Sửa địa chỉ" |

**Menu thư mục con của ›:**
- Liệt kê trên `runner_` bằng `fs_.Enumerate(path)`, chỉ lấy thư mục; ẩn thư mục ẩn trừ khi `showHidden_`.
- Sắp xếp bằng `BuildOrder(snapshot, SortSpec{}, filter)`.
- Gửi kết quả về UI thread rồi mới hiện menu; chỉ hiện nếu tab vẫn ở cùng thư mục.
- Tối đa khoảng 60 mục, có cuộn. Thư mục con đang nằm trên đường dẫn hiện tại được tô đậm (`MFS_DEFAULT`).

**Vẽ:** đoạn đang rê chuột có nền `theme_.hover`; đoạn cuối chữ đậm hơn (`TextStyle::Normal` màu `text`, các đoạn khác `textDim`).

### Thêm

- Thêm hàm `SetClipboardText(HWND, std::wstring)` vào `ShellIntegration`.
- Có thể thêm "Sao chép đường dẫn" vào menu nền của danh sách cho tiện.

### Kiểm tra

- [ ] Bấm từng đoạn để lên đúng cấp.
- [ ] Menu › hiện đúng thư mục con, kể cả ổ gốc.
- [ ] Đường dẫn rất dài: nút « xuất hiện, menu « đúng thứ tự.
- [ ] Đường dẫn UNC.
- [ ] Sửa và dán đường dẫn rồi Enter để chuyển thư mục; Esc huỷ.
- [ ] "Sao chép địa chỉ" dán vào Notepad ra đúng `C:\...`.

---

## Mục 7 — Con trỏ bàn tay

Trong `MainWindow::OnSetCursor()` (đã có nhánh `IDC_SIZEWE`):
- Thêm `IDC_HAND` cho `HitKind::Sidebar`, `SidebarSection`, `Crumb`, `CrumbChevron`, `CrumbOverflow`.
- `IDC_SIZEWE` cho `HeaderDivider` và `PreviewSplitter` (mục 2).
- `WM_SETCURSOR` hiện chỉ xử lý khi `LOWORD(lp) == HTCLIENT`, như vậy là đủ.

---

## Mục 8 — Sidebar chia mục, thu gọn được, có "Gần đây"

### Các mục

| Mục | Nội dung | Mặc định |
|---|---|---|
| Truy cập nhanh | `places_` (Home, Desktop, Downloads, Documents, Pictures, Music, Videos) | Mở |
| Đã ghim | `pinned_`; rỗng thì hiện một dòng mờ "Chuột phải vùng trống → Ghim" | Mở |
| Gần đây | `env_.RecentItems(15)` (mục 0), gọi trong `ReloadPlaces` trên `runner_` | **Thu gọn** |
| Máy tính | `drives_` | Mở |

### Thay đổi

- `SidebarItem` có thêm `int section` và loại `Recent` (kèm `bool directory`).
- Mục tiêu đề (`Header`) đổi thành `HitKind::SidebarSection` với `index = section`. Bấm vào thì đảo `sectionCollapsed_[section]`.
- Vẽ tiêu đề: glyph `E70D` (đang mở) hoặc `E76C` (thu gọn) bên trái, chữ nhỏ màu `textDim`.
- Mục thuộc phần đang thu gọn thì không đưa vào `sidebarRows_`.
- Bấm một mục Gần đây:
  - Là thư mục → `NavigateActive(path)`.
  - Là file → `NavigateActive(parent)` rồi `ExpectSelection(tabId, fileName)` để chọn sẵn file.
  - Chuột phải: "Mở file", "Mở thư mục chứa", "Mở trong Explorer".
- Lưu trong phiên: `sidebarCollapsed=` dạng bitmask. Mặc định chỉ bit của "Gần đây" bật.

### Kiểm tra

- [ ] Thu gọn/mở rộng từng mục; đóng mở lại app vẫn giữ trạng thái.
- [ ] Ghim và bỏ ghim thì mục Đã ghim cập nhật.
- [ ] Mở một file trong Explorer → trong khoảng 30 giây (hoặc khi bấm làm mới) mục Gần đây có file đó.
- [ ] Sidebar cuộn được khi nội dung dài hơn cửa sổ.

---

## Cách build và kiểm tra

```bash
cmake -B build -S . && cmake --build build && ctest --test-dir build
```

Khi build bằng MSVC từ Git Bash, phải gọi `vcvars64.bat` trước. Script mẫu trong lần làm trước:

```bat
call "C:\Program Files\Microsoft Visual Studio\2022\Preview\VC\Auxiliary\Build\vcvars64.bat"
cmake -G Ninja -S <repo> -B <build> -DCMAKE_BUILD_TYPE=Debug
cmake --build <build>
```

Cách đã dùng để kiểm tra UI không cần người bấm:
- Chụp cửa sổ bằng `PrintWindow(hwnd, dc, PW_RENDERFULLCONTENT)`.
- Gửi `WM_LBUTTONDOWN/UP`, `WM_MOUSEMOVE`, `WM_KEYDOWN` bằng `PostMessage`.
- Đổi kiểu xem/thiết lập bằng cách sửa `%APPDATA%\DualNativeFileManager\session.txt` rồi mở lại app.

## Lưu ý đã gặp

- **App đang chạy khoá file `.exe`**: link sẽ lỗi. Đóng app trước, hoặc build vào thư mục build khác.
- **App chỉ chạy một instance**: chạy lần hai sẽ chuyển đường dẫn sang cửa sổ cũ rồi thoát. Muốn chạy bản mới thì phải đóng bản cũ.
- **Đóng app sẽ ghi đè `session.txt`**: sao lưu file này trước khi thử, trả lại sau khi xong.
- **Gửi phím bằng `PostMessage` không giả lập được Ctrl/Shift**, vì code đọc `GetKeyState`. Thao tác cần phím bổ trợ phải thử bằng tay.
- **Menu (`TrackPopupMenu`) và kéo-thả (`DoDragDrop`) là vòng lặp modal**: script gửi message sẽ bị chặn; thử bằng tay.
- **Comment C++ kết thúc bằng `\`** nối luôn dòng sau vào comment (đã gặp với `// Ctrl+\`). MSVC báo warning C4010.
- **PowerShell có alias `LP` = `Out-Printer`**: đừng đặt tên hàm trùng.
- **`windows.h` có macro `CreateDirectory`**: method của port tên là `MakeDirectory` vì lý do này. Tránh đặt tên method trùng hàm Win32 (`CopyFile`, `DeleteFile`, `MoveFile`…).
- **Icon cỡ jumbo (256px)** của loại file không có icon lớn chỉ là icon 48px ở góc khung; đã xử lý trong `Win32IconProvider::SystemIcon`.

## Sau khi xong

Cập nhật [docs/ARCHITECTURE.md](../ARCHITECTURE.md) §11.1: phần bố cục, bảng phím tắt (Alt+D, kéo-thả, Ctrl/Shift khi thả) và mục "Chưa có / chưa kiểm tra" (bỏ "kéo-thả" khỏi danh sách).
