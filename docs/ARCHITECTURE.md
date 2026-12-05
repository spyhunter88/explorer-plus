# Kiến trúc ExplorerPlus

> Trạng thái (2026-11-16, sau 0.8.0): mô tả kiến trúc **đang chạy** trên Windows; phần macOS đã có mã nguồn (§11.3) nhưng chưa biên dịch / chạy trên máy Mac. Các mục **[QĐ]** là quyết định đã chốt (bảng §15). Chỗ code khác thiết kế ban đầu được ghi ngay tại mục đó; việc còn dở theo dõi ở [docs/plans/architecture-fixes.md](plans/architecture-fixes.md).
> Tài liệu này bổ sung cho [Huong_Dan_Kien_Truc_Dual_Native.md](../GUIDE/compatibility/Huong_Dan_Kien_Truc_Dual_Native.md). Khi hai tài liệu mâu thuẫn, tài liệu này được ưu tiên.

## Mục lục

1. [Mục tiêu và phi mục tiêu](#1-mục-tiêu-và-phi-mục-tiêu)
2. [Tổng quan các tầng](#2-tổng-quan-các-tầng)
3. [Quy tắc phụ thuộc](#3-quy-tắc-phụ-thuộc)
4. [Mô hình luồng (Threading)](#4-mô-hình-luồng-threading)
5. [Mã hoá chuỗi và đường dẫn](#5-mã-hoá-chuỗi-và-đường-dẫn)
6. [Mô hình dữ liệu và ownership](#6-mô-hình-dữ-liệu-và-ownership)
7. [Interface giữa các tầng](#7-interface-giữa-các-tầng)
8. [Các luồng dữ liệu chính](#8-các-luồng-dữ-liệu-chính)
9. [JobQueue — thao tác file nền](#9-jobqueue--thao-tác-file-nền)
10. [Xử lý lỗi](#10-xử-lý-lỗi)
11. [Rendering](#11-rendering)
12. [Khởi động, single-instance và vòng đời](#12-khởi-động-single-instance-và-vòng-đời)
13. [Mục tiêu hiệu năng](#13-mục-tiêu-hiệu-năng)
14. [Kiểm thử](#14-kiểm-thử)
15. [Bảng quyết định kiến trúc](#15-bảng-quyết-định-kiến-trúc)
16. [Câu hỏi còn mở](#16-câu-hỏi-còn-mở)

---

## 1. Mục tiêu và phi mục tiêu

**Mục tiêu**
- File manager hai panel (side-by-side), nhiều tab mỗi panel, chạy native trên Windows 10+ và macOS 13+.
- Cảm giác "tức thì": mở thư mục, cuộn, chọn file không bao giờ làm đứng UI, kể cả thư mục 100k+ file hoặc ổ mạng chậm.
- Logic nghiệp vụ viết **một lần** trong Core (C++20 chuẩn), kiểm thử được mà không cần OS thật.

**Phi mục tiêu (giai đoạn đầu)**
- Linux, mobile.
- Cross-platform UI toolkit (Qt, Electron, ...). UI được viết riêng cho từng OS — đây là chủ đích, không phải nợ kỹ thuật.
- Plugin system, scripting.

---

## 2. Tổng quan các tầng

```mermaid
flowchart TB
    subgraph UI["ui/ (win32 | macos)"]
        Window["Window + Input"]
        Renderer["Renderer (Direct2D | CoreAnimation/Metal)"]
    end

    subgraph Core["core/ (C++20 thuần)"]
        App["AppController"]
        Tabs["TabManager"]
        VFS["VirtualFS (snapshot + view)"]
        Jobs["JobQueue"]
    end

    subgraph Platform["platform/ (win32 | macos)"]
        FS["IFileSystem"]
        Watch["IDirectoryWatcher"]
        Shell["ShellIntegration (ui/win32, gọi thẳng Shell)"]
        Host["IAppHost (dispatch)"]
        Env["IEnvironment, ILaneLock"]
    end

    Window -- "lệnh người dùng" --> App
    App --> Tabs --> VFS
    App --> Jobs
    VFS -- "liệt kê, đọc metadata" --> FS
    Jobs -- "copy/move/delete" --> FS
    VFS -- "đăng ký theo dõi" --> Watch
    App -- "PostToUI, RequestRender" --> Host
    Renderer -- "đọc ViewModel (read-only)" --> App
    Window -- "context menu, icon" --> Shell
```

| Tầng | Ngôn ngữ | Được phép dùng | Trách nhiệm |
|---|---|---|---|
| `core/` | C++20 chuẩn | STL, không gì khác | Trạng thái ứng dụng, tab, sắp xếp/lọc, hàng đợi job, chính sách xử lý xung đột |
| `platform/` | C++ (Win), Objective-C++ (Mac) | API hệ điều hành | Hiện thực các interface trong `core/ports/`: liệt kê file, copy, watcher, shell, IPC |
| `ui/` | C++ (Win), Objective-C++ (Mac) | Direct2D/DirectWrite/WIC; AppKit/CoreGraphics/Metal | Cửa sổ, input, layout, vẽ, upload icon lên GPU |

**Điểm khác với tài liệu cũ:** `IOSBackend` được tách thành nhiều interface nhỏ (xem §7), và **vị trí trên màn hình (x, y) không bao giờ đi vào Core**.

---

## 3. Quy tắc phụ thuộc

```
ui/        ──► core/   (và platform/ cho phần shell cần HWND/NSView)
platform/  ──► core/ports/   (chỉ hiện thực interface)
core/      ──► (không phụ thuộc gì ngoài STL)
```

Quy tắc:
1. `core/` **không** `#include` bất kỳ header nào của OS (`<windows.h>`, `<Foundation/...>`, `<CoreServices/...>`), không chứa tên hàm OS kể cả trong comment hướng dẫn hiện thực (ví dụ `CopyFileExW` phải nằm trong `platform/win32`).
2. `core/` không include file nào từ `platform/` hay `ui/`.
3. `platform/` không include `ui/`.

**[QĐ-1] Ép quy tắc bằng build, không bằng kỷ luật.** Hiện `CMakeLists.txt` build tất cả vào một target và thêm cả 3 thư mục include cho mọi file, nên `core/` vẫn include được `platform/`. Đề xuất:

```cmake
add_library(dnfm_core STATIC ${CORE_SOURCES})
target_include_directories(dnfm_core PUBLIC src/core)      # core chỉ thấy chính nó

add_library(dnfm_platform STATIC ${PLATFORM_SOURCES})
target_link_libraries(dnfm_platform PUBLIC dnfm_core)

add_executable(${PROJECT_NAME} ... ${UI_SOURCES})
target_link_libraries(${PROJECT_NAME} PRIVATE dnfm_core dnfm_platform)
```

Đã hiện thực trong [CMakeLists.txt](../CMakeLists.txt):
- Target `dnfm_check_core_includes` chạy [cmake/CheckCoreIncludes.cmake](../cmake/CheckCoreIncludes.cmake) mỗi lần build và báo lỗi nếu `src/core` include header OS (`windows.h`, `Foundation/`, `unistd.h`...), `platform/`, `ui/` hoặc `../`.
- Mặc định build `dnfm_core` + `dnfm_core_tests` (mọi OS); trên Windows thêm `dnfm_platform` + `dnfm_platform_tests` (`DNFM_BUILD_PLATFORM`) và ứng dụng `ExplorerPlus.exe` (`DNFM_BUILD_APP`). Trên macOS cũng vậy: `dnfm_platform` (`src/platform/macos`) + `dnfm_platform_tests` và `ExplorerPlus.app` (§11.3).

Bố cục `src/core` hiện tại:

```text
src/core/
 ├── IPlatform.h          # include gộp các port + struct PlatformPorts
 ├── JobQueue.h           # §9
 ├── VirtualFS.h          # §6.3, §8
 ├── TabManager.h         # §6.4
 ├── model/               # Path, FileEntry/DirectorySnapshot, FsError, Bitmap
 ├── ports/               # IFileSystem, IDirectoryWatcher, IIconProvider, IAppHost, IEnvironment
 └── util/                # Expected, CancellationToken
```

---

## 4. Mô hình luồng (Threading)

Đây là quyết định quan trọng nhất của kiến trúc vì cả AppKit lẫn Direct2D đều yêu cầu thao tác UI trên một luồng duy nhất.

**[QĐ-2] Mô hình "single owner": toàn bộ trạng thái Core thuộc về UI thread.**

| Luồng | Số lượng | Được làm | Không được làm |
|---|---|---|---|
| **UI thread** (main) | 1 | Xử lý input, đọc/ghi trạng thái Core (`TabManager`, `VirtualFS`), vẽ, gọi shell context menu | Gọi I/O đồng bộ (liệt kê thư mục, đọc metadata, mở file mạng) |
| **Enumeration workers** | pool nhỏ (2–4) | Liệt kê thư mục, sắp xếp snapshot lớn | Chạm vào trạng thái Core |
| **Job workers** | 1 cho mỗi ổ vật lý đích (§9) | Copy/move/delete | Chạm vào trạng thái Core |
| **Thumbnail/icon workers** | pool nhỏ; trên Win là luồng **COM STA** | Trích icon/thumbnail ra bitmap CPU | Upload GPU (việc của UI) |
| **Watcher thread** | 1 (Win) / dispatch queue (Mac) | Nhận sự kiện thay đổi file | Chạm vào trạng thái Core |

Quy tắc giao tiếp:
1. Luồng nền **chỉ tạo ra dữ liệu bất biến** (ví dụ `DirectorySnapshot`, `JobProgress`, `IconBitmap`) rồi gửi về UI thread qua `IAppHost::PostToUI(std::function<void()>)`.
   - Win: `PostMessage(hwnd, WM_APP_DISPATCH, ...)` + hàng đợi có mutex.
   - Mac: `dispatch_async(dispatch_get_main_queue(), ...)`.
2. `IAppHost::RequestRender()` **an toàn khi gọi từ mọi luồng** và được gộp (coalesce): gọi 1000 lần trong một frame chỉ vẽ một lần.
3. Không có mutex nào bảo vệ trạng thái Core — vì chỉ một luồng chạm vào nó. Mutex chỉ xuất hiện bên trong hạ tầng (hàng đợi job, hàng đợi dispatch).
4. Mọi tác vụ nền nhận một `CancellationToken`. Khi người dùng rời thư mục, token của lần liệt kê cũ bị huỷ và kết quả trả về muộn bị bỏ qua (kiểm tra `generation` trước khi áp dụng).

> Ghi chú portability: không dựa vào `std::jthread`/`std::stop_token` — libc++ của Apple hỗ trợ chậm. Dùng `CancellationToken` tự viết (một `std::shared_ptr<std::atomic<bool>>`).

```mermaid
sequenceDiagram
    participant UI as UI thread
    participant W as Enumeration worker
    UI->>W: Enumerate(path, token, gen=42)
    Note over UI: vẫn vẽ, nhận input; hiển thị spinner sau 150ms
    W-->>UI: PostToUI(snapshot, gen=42)
    UI->>UI: if gen == tab.currentGen → áp dụng snapshot
    UI->>UI: RequestRender()
```

---

## 5. Mã hoá chuỗi và đường dẫn

Vấn đề: `std::wstring` là UTF-16 trên Windows nhưng UTF-32 trên macOS. Code Core dùng `wstring` sẽ chạy khác nhau (độ dài, cắt chuỗi, so sánh) giữa hai nền tảng.

**[QĐ-3] Core dùng UTF-8 (`std::string`) cho mọi tên file và đường dẫn.**
- Platform chịu trách nhiệm chuyển đổi tại biên: Win `MultiByteToWideChar/WideCharToMultiByte` (CP_UTF8), Mac `NSString`/`fileSystemRepresentation`.
- Kiểu tiện ích trong Core: `using Utf8 = std::string;` và `struct Path { Utf8 value; }` với các hàm `Parent()`, `Join()`, `FileName()` dùng dấu phân cách chuẩn hoá `/`; platform đổi sang `\` khi gọi API Windows.
- Đường dẫn dài trên Windows: platform tự thêm tiền tố `\\?\` (và khai báo `longPathAware` trong manifest).
- Chuẩn hoá Unicode: macOS (APFS) giữ nguyên dạng byte nhưng HFS+ trả về NFD. Core **không** tự chuẩn hoá tên; khi so sánh/tìm kiếm, dùng khoá so sánh do platform cung cấp (xem dưới).

**Sắp xếp tự nhiên ("file2" < "file10") và không phân biệt hoa thường:** việc này phụ thuộc locale. Đề xuất platform tính trước một `sortKey` (byte string) cho mỗi item khi liệt kê (Win: `LCMapStringEx` với `LCMAP_SORTKEY | SORT_DIGITSASNUMBERS`; Mac: dùng `localizedStandardCompare` khi sắp xếp trong platform, hoặc tạo key tương đương). Core chỉ so sánh `sortKey` bằng `memcmp` → nhanh và giống hành vi Explorer/Finder.

Giá phải trả: chuyển UTF-16 → UTF-8 cho 100k tên mất vài ms trên Windows. Chấp nhận được so với lợi ích một code path duy nhất.

---

## 6. Mô hình dữ liệu và ownership

### 6.1 Bỏ `void* osSpecificHandle` trên từng item

Thiết kế hiện tại giữ một PIDL/file-id cho **mỗi** file. Vấn đề:
- Không rõ ai cấp phát/giải phóng → rò rỉ hoặc use-after-free khi copy `FileItem`.
- Tạo PIDL cho 100k file (`SHParseDisplayName`) chậm hơn nhiều so với bản thân việc liệt kê.
- Phần lớn item không bao giờ cần handle (chỉ cần khi mở context menu hoặc lấy thumbnail).

**[QĐ-4] Item không giữ handle OS. Handle được tạo lười (lazy) từ đường dẫn khi cần, bên trong platform.**

### 6.2 Cấu trúc dữ liệu

```cpp
// core/model/FileEntry.h
struct FileEntry {
    uint32_t nameOffset;     // vào DirectorySnapshot::nameArena
    uint16_t nameLength;
    uint16_t flags;          // IsDirectory, IsHidden, IsSymlink, IsSystem, IsReadOnly...
    uint64_t size;
    int64_t  modifiedTime;   // Unix time, đơn vị 100ns
    uint32_t sortKeyOffset;  // vào sortKeyArena
    uint32_t iconClass;      // id nhóm icon (theo phần mở rộng), 0 = cần icon riêng
};

// Bất biến sau khi tạo. Chia sẻ giữa các luồng bằng shared_ptr<const>.
struct DirectorySnapshot {
    Path                   path;
    std::vector<FileEntry> entries;
    std::string            nameArena;     // tất cả tên nối liền, UTF-8
    std::string            sortKeyArena;
    uint64_t               generation;
    std::optional<FsError> partialError;  // ví dụ: một số file không đọc được
};
```

Lý do dùng arena thay vì `std::vector<std::string>`: 100k file → 1 lần cấp phát thay vì 100k, cache-friendly khi sắp xếp và vẽ.

### 6.3 View (sắp xếp/lọc)

```cpp
struct DirectoryView {
    std::shared_ptr<const DirectorySnapshot> snapshot;
    std::vector<uint32_t> order;      // chỉ số vào snapshot->entries sau sort/filter
    SortSpec   sort;                  // cột + chiều
    FilterSpec filter;                // chuỗi lọc, ẩn file ẩn...
};
```

Đổi cột sắp xếp chỉ tạo lại `order`, không đụng snapshot. Với snapshot > 20k item, việc sắp xếp chạy trên worker rồi gửi `order` mới về UI.

### 6.4 Tab và panel

```cpp
struct TabState {
    TabId id;
    Path  currentPath;
    std::vector<Path> backStack, forwardStack;
    DirectoryView view;
    Selection selection;              // tập chỉ số + anchor + focus, theo FileEntry
    uint32_t  scrollTopIndex;         // theo hàng, không phải pixel
    uint64_t  pendingGeneration;
    LoadState loadState;              // Idle | Loading | Error
};

struct PaneState { std::vector<TabState> tabs; size_t activeTab; };

struct AppState  { PaneState left, right; PaneSide activePane; };
```

Lưu ý: `selection` phải được ánh xạ lại theo **tên** khi snapshot mới đến (do watcher), vì chỉ số thay đổi.

Ownership tóm tắt:

| Đối tượng | Chủ sở hữu | Luồng được ghi |
|---|---|---|
| `AppState`, `TabState`, `DirectoryView` | `AppController` | UI |
| `DirectorySnapshot` | `shared_ptr<const>` chia sẻ | Không ai (bất biến) |
| Handle OS (PIDL, `NSURL`, `HANDLE`) | Platform, phạm vi RAII trong một lời gọi | Platform |
| Bitmap GPU (`ID2D1Bitmap`, `MTLTexture`) | UI, cache theo `iconClass` / đường dẫn | UI |

---

## 7. Interface giữa các tầng

Các interface ("ports") đặt trong `core/ports/`. Tất cả có destructor ảo.

```cpp
// core/ports/IFileSystem.h — gọi từ luồng nền, KHÔNG gọi từ UI thread
class IFileSystem {
public:
    virtual ~IFileSystem() = default;

    virtual Result<DirectorySnapshot> Enumerate(const Path& dir, const CancellationToken&) = 0;
    virtual Result<FileEntryDetails>  Stat(const Path& p) = 0;
    virtual VolumeInfo                GetVolume(const Path& p) = 0;   // id ổ vật lý, loại (SSD/HDD/mạng), clone support

    virtual Result<void> Copy  (const Path& src, const Path& dst, CopyOptions, IProgressSink&, const CancellationToken&) = 0;
    virtual Result<void> Move  (const Path& src, const Path& dst, MoveOptions, IProgressSink&, const CancellationToken&) = 0;
    virtual Result<void> Trash (const Path& p) = 0;
    virtual Result<void> Delete(const Path& p, const CancellationToken&) = 0;   // xoá vĩnh viễn
    virtual Result<void> MakeDirectory(const Path& p) = 0;
    virtual Result<void> Rename(const Path& p, const Utf8& newName) = 0;
};

// core/ports/IDirectoryWatcher.h
class IDirectoryWatcher {
public:
    virtual ~IDirectoryWatcher() = default;
    // Callback gọi trên luồng watcher; Core tự PostToUI.
    virtual WatchId Watch(const Path& dir, std::function<void(const ChangeBatch&)> onChange) = 0;
    virtual void    Unwatch(WatchId) = 0;
};

// core/ports/IAppHost.h — hiện thực bởi ui/
class IAppHost {
public:
    virtual ~IAppHost() = default;
    virtual void PostToUI(std::function<void()> task) = 0;   // an toàn mọi luồng
    virtual void RequestRender() = 0;                         // an toàn mọi luồng, coalesce
};

// core/ports/IIconProvider.h — trả về bitmap CPU, UI tự upload GPU
class IIconProvider {
public:
    virtual ~IIconProvider() = default;
    virtual Result<Bitmap> GetIcon(const Path& p, uint32_t sizePx) = 0;
    virtual Result<Bitmap> GetThumbnail(const Path& p, uint32_t sizePx, const CancellationToken&) = 0;
};
```

Những thứ **cố ý không** nằm trong Core:
- **Context menu native** (`IContextMenu` trên Win, `NSMenu` trên Mac): cần `HWND`/`NSView` và phải chạy modal trên UI thread → do `ui/` gọi thẳng `platform/` với danh sách `Path` lấy từ Core.
- **Drag & drop, clipboard**: tương tự, thuộc `ui/` + `platform/`. Core chỉ cung cấp "danh sách path đang chọn" và nhận lệnh "dán các path này vào thư mục X" (đi qua JobQueue).
- **`DrawThumbnail(x, y)`**: bỏ. Core không biết layout; UI hỏi Core "item ở hàng i là gì" và tự vẽ.

Interface cũ → mới:

| Cũ | Mới |
|---|---|
| `IUIBackend::RequestRenderFrame` | `IAppHost::RequestRender` |
| `IUIBackend::OnProgressUpdate` | Core cập nhật `JobProgress` trong state + `RequestRender` |
| `IUIBackend::DrawThumbnail` | Bỏ — UI tự vẽ từ ViewModel |
| `IOSBackend::ListDirectoryFast` | `IFileSystem::Enumerate` (có cancel, có lỗi) |
| `IOSBackend::OpenNativeContextMenu` | `ui/` gọi `platform/` trực tiếp |
| `IOSBackend::ExtractIconToGPU` | `IIconProvider::GetIcon` (CPU) + UI upload |
| `IOSBackend::CheckSingleInstanceIPC` | `ui/` gọi trong hàm `main`, trước khi tạo Core (§12) |

### 7.1 Hiện thực Windows ([src/platform/win32](../src/platform/win32))

| Port | Lớp | API chính | Ghi chú |
|---|---|---|---|
| `IFileSystem` | `Win32FileSystem` | `FindFirstFileExW` (`FindExInfoBasic`, `LARGE_FETCH`), `CopyFileExW`, `MoveFileExW`, `IFileOperation` | Mọi đường dẫn đi qua `\\?\` → không giới hạn 260 ký tự |
| `IDirectoryWatcher` | `Win32Watcher` | `ReadDirectoryChangesW` + 1 I/O completion port, 1 luồng | Mở thư mục với `FILE_SHARE_DELETE` để không chặn việc xoá/đổi tên |
| `IIconProvider` | `Win32IconProvider` | `SHGetFileInfoW` + system image list; `IShellItemImageFactory` cho thumbnail | Trả bitmap premultiplied; cỡ thật theo image list (16/32/48/256) |
| `IEnvironment` | `Win32Environment` | `SHGetKnownFolderPath` | |

Chi tiết đáng chú ý:
- **Sort key:** `LCMapStringEx(LCMAP_SORTKEY | LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS)` → cùng thứ tự với Explorer.
- **iconClass:** băm phần mở rộng; `.exe`, `.lnk`, `.ico`, `.url`... và thư mục có thể tuỳ biến icon (ReadOnly/System) → 0 (icon riêng). Hằng số ở [Win32Util.h](../src/platform/win32/Win32Util.h).
- **Ổ vật lý (lane của JobQueue):** `IOCTL_STORAGE_GET_DEVICE_NUMBER` trên volume mở với quyền 0 (không cần admin) → `PhysicalDriveN`; SSD/HDD qua `StorageDeviceSeekPenaltyProperty`; ổ mạng: mỗi share một lane.
- **Copy:** huỷ bằng `PROGRESS_CANCEL` → Windows tự xoá file đích ghi dở. File ≥ 256 MB dùng `COPY_FILE_NO_BUFFERING`.
- **Move:** không dùng `MOVEFILE_COPY_ALLOWED`; khác volume trả `NotSupported` để JobQueue tự copy + xoá (có tiến độ, hỏi xung đột).
- **Delete (vĩnh viễn):** tự duyệt cây, gỡ thuộc tính chỉ đọc, **không đi vào junction/symlink** (chỉ xoá liên kết).
- **Trash:** chỉ ổ cố định; ổ khác trả `NotSupported` để UI hỏi xoá vĩnh viễn. Có `FOF_WANTNUKEWARNING` để Shell không âm thầm xoá vĩnh viễn khi Thùng rác từ chối (file quá lớn). `TrashMany` gom tối đa 2.000 mục vào một `IFileOperation` (kèm `IFileOperationProgressSink`: báo từng mục, huỷ trong `PreDeleteItem`) — gọi `Trash` từng mục tốn ~60 ms/lần. `PostDeleteItem` trả mục trong Thùng rác (`<ổ>\$Recycle.Bin\<SID>\$R…`) → `OnItemTrashedAs`; `RestoreFromTrash` đổi tên `$R…` về chỗ cũ và xoá `$I…` đi kèm (đúng việc nút Restore của Thùng rác làm). Test chỉ chạy khi đặt `DNFM_TEST_RECYCLE_BIN` (ghi vào Thùng rác thật).
- **Tên phương thức:** `IFileSystem::MakeDirectory` (không phải `CreateDirectory`) vì `windows.h` định nghĩa macro `CreateDirectory`.

Test tích hợp ([tests/platform/win32](../tests/platform/win32)) chạy trên thư mục tạm thật: Unicode, đường dẫn > 260 ký tự, huỷ copy, junction, watcher (thêm/đổi tên/xoá, thư mục bị xoá, huỷ khi còn I/O chờ), icon, và một test đầu-cuối Core + Win32 (copy bằng JobQueue → tab đích tự cập nhật qua watcher → xoá thư mục đang mở → lên thư mục cha).

---

## 8. Các luồng dữ liệu chính

### 8.1 Mở thư mục

1. UI nhận Enter/double-click → `AppController::Navigate(tab, path)`.
2. Core tăng `pendingGeneration`, huỷ token lần liệt kê trước, đặt `loadState = Loading`, giữ snapshot cũ trên màn hình.
3. Worker gọi `IFileSystem::Enumerate`.
   - Win: `FindFirstFileExW(FindExInfoBasic, FIND_FIRST_EX_LARGE_FETCH)` hoặc `GetFileInformationByHandleEx(FileIdBothDirectoryInfo)`.
   - Mac: `getattrlistbulk()`.
4. Worker gửi snapshot về UI → Core kiểm tra generation → tạo `DirectoryView` → `RequestRender`.
5. Sau đó (nền): đăng ký watcher, yêu cầu icon cho các hàng **đang hiển thị**.

Thư mục rất lớn hoặc ổ mạng: cho phép worker gửi **snapshot từng phần** (ví dụ mỗi 5k item hoặc mỗi 100ms) để hàng đầu tiên hiện ra sớm. *(Chưa hiện thực.)*

Đã hiện thực trong [TabManager.cpp](../src/core/TabManager.cpp):
- **Chỉ commit khi thành công.** `currentPath`, `backStack`, `forwardStack` chỉ đổi khi liệt kê thành công. Lỗi (`NotFound`, `AccessDenied`...) → tab ở lại thư mục cũ, `loadState = Error`, `lastError` có chi tiết.
- **Đi lên thư mục cha** (GoUp, Back, hoặc gõ đường dẫn cha) → focus vào thư mục vừa rời.
- **Đổi sort/filter khi đang tải** → kết quả đến được dựng lại theo cấu hình mới, không cần tải lại.
- Thư mục < `asyncSortThreshold` (mặc định 20.000 mục) sort ngay trên UI thread; lớn hơn thì sort trên worker (`VirtualFS::BuildView`).

### 8.2 Thay đổi trên đĩa (watcher)

1. Win `ReadDirectoryChangesW` / Mac FSEvents (`kFSEventStreamCreateFlagFileEvents`) gửi sự kiện.
2. Core gộp sự kiện trong cửa sổ ~100ms (debounce).
3. **Liệt kê lại toàn bộ** thư mục (đã hiện thực trong [VirtualFS.cpp](../src/core/VirtualFS.cpp)). Không vá snapshot bằng `Stat` vì `sortKey` và `iconClass` chỉ platform tính được trong `Enumerate`. Nếu đo thấy chậm với thư mục lớn, cân nhắc thêm `IFileSystem::EnumerateEntries(dir, names)` để chỉ lấy các mục thay đổi.
4. Ánh xạ lại selection (entries, anchor, focus) theo tên; giữ vị trí cuộn (kẹp lại nếu vượt số hàng).

Debounce dùng một luồng timer riêng trong VirtualFS (không chiếm worker). Mỗi subscription có tối đa một lần flush đang chờ; sự kiện đến trong lúc chờ được gộp.

### 8.2.1 Thư mục đang mở bị mất

Khi thư mục đang mở không liệt kê lại được (bị xoá, mất quyền, mất mạng) — phát hiện qua watcher hoặc khi Refresh thất bại:

1. Tab chuyển sang `loadState = Error`, `lastError` và `lost` (`DirectoryLost`) có giá trị. **View cũ vẫn được giữ** để người dùng còn thấy nội dung trước đó.
2. Core kiểm tra thư mục cha trực tiếp trên worker (`VirtualFS::ProbeDirectory`): `lost.parentStatus` đi từ `Checking` sang `Available` hoặc `Missing`.
3. UI hiện thông báo kèm hai lựa chọn, gọi `TabManager::ResolveLostDirectory(id, action)`:

| Lựa chọn | Bật khi | Kết quả |
|---|---|---|
| Lên thư mục cha | `parentStatus == Available` | Mở thư mục cha; thư mục đã mất **không** được đẩy vào lịch sử Back |
| Đóng tab | `CanCloseTab(id)` (không phải tab cuối của panel) | Đóng tab |

4. Nếu mở thư mục cha cũng thất bại, tab vẫn ở trạng thái "mất" để người dùng chọn lại. Nếu thư mục được tạo lại và Refresh thành công, trạng thái "mất" tự xoá.

Yêu cầu với platform watcher: khi thư mục đang theo dõi bị xoá hoặc handle theo dõi hỏng (Win: `ReadDirectoryChangesW` trả lỗi; Mac: `kFSEventStreamEventFlagRootChanged`), phải gửi một `ChangeBatch` (có thể rỗng) để VirtualFS liệt kê lại và phát hiện lỗi.

### 8.3 Copy/Move

Xem §9. Người dùng nhấn F5 → Core tạo `Job` với danh sách nguồn + đích → `JobQueue::Submit` → tiến độ cập nhật vào `AppState.jobs` → UI vẽ thanh tiến độ.

---

## 9. JobQueue — thao tác file nền

Thiết kế hiện tại: 1 worker, 1 cờ `isCanceled` chung, `ProcessJob` trả về `bool`. Không đủ cho: nhiều ổ song song, huỷ từng job, hỏi người dùng khi trùng tên.

**[QĐ-5] Mỗi ổ vật lý đích có một hàng đợi tuần tự riêng.**
- "Wait 1-by-1" trong tài liệu cũ được hiểu là: các job ghi vào **cùng một ổ** chạy tuần tự (tránh HDD bị seek loạn, SSD bị chia băng thông). Job ghi vào ổ khác chạy song song.
- `VolumeInfo.physicalId` do platform cung cấp. Ổ mạng: mỗi share là một hàng đợi.
- Người dùng có thể kéo một job sang "chạy ngay" (bỏ qua hàng đợi).

Vòng đời một job:

```mermaid
stateDiagram-v2
    [*] --> Queued
    Queued --> Scanning: tới lượt
    Scanning --> Running: đã đếm tổng size/số file
    Running --> WaitingForUser: trùng tên / lỗi cần quyết định
    WaitingForUser --> Running: người dùng chọn
    Running --> Paused
    Paused --> Running
    Running --> Completed
    Running --> Failed
    Queued --> Cancelled
    Running --> Cancelled
    Paused --> Cancelled
    WaitingForUser --> Cancelled
```

Chi tiết:
- **Mỗi job có `JobId` và `CancellationToken` riêng.** Bỏ cờ `isCanceled` chung.
- **Pause** hiện thực bằng chờ trên condition variable giữa các chunk; platform copy theo chunk để có thể dừng (Win `CopyFileExW` với progress routine trả `PROGRESS_STOP`/`PROGRESS_CANCEL`; Mac `copyfile()` với callback, hoặc `clonefile()` trên APFS khi cùng volume — tức thì).
- **Xung đột (file đã tồn tại):** worker gửi `ConflictRequest` về UI và **chờ** câu trả lời (Ghi đè / Bỏ qua / Đổi tên / Áp dụng cho tất cả). Chính sách "áp dụng cho tất cả" lưu trong job.
- **Tiến độ:** worker cập nhật số liệu nguyên tử (`bytesDone`, `filesDone`, `currentFile`); UI đọc theo nhịp frame, không đẩy sự kiện cho mỗi chunk. Tốc độ MB/s tính bằng trung bình trượt 2–3 giây.
- **Move cùng volume** = rename (tức thì). Khác volume = copy + xoá nguồn, chỉ xoá sau khi copy thành công từng file.
- **Delete** mặc định là đưa vào Thùng rác (Win `IFileOperation` với `FOFX_RECYCLEONDELETE`; Mac `-[NSFileManager trashItemAtURL:...]`). Xoá vĩnh viễn cần xác nhận riêng.
- **Kết thúc ứng dụng khi còn job:** hỏi người dùng; nếu thoát thì huỷ và chờ tối đa vài giây cho file đang ghi dở được dọn.

### 9.1 Hiện thực ([JobQueue.cpp](../src/core/JobQueue.cpp))

**Luồng:** một *router thread* gọi `IFileSystem::GetVolume` để xác định lane (I/O không chạy trên UI thread); mỗi `physicalId` có một *lane thread*; `RunNow` chạy job trên một thread riêng. Job tạm dừng khi chưa chạy không chặn lane.

**Lane giữa các cửa sổ:** mỗi cửa sổ là một tiến trình có `JobQueue` riêng, nên lane thread giữ thêm khoá liên tiến trình `ILaneLock` (Win: named mutex `Local\ExplorerPlus.Lane.<hash physicalId>`) trong suốt một job. Hai cửa sổ cùng copy vào một ổ chạy lần lượt; job đang chờ cửa sổ kia vẫn ở `Queued` (huỷ / tạm dừng / `RunNow` như thường). `RunNow` không lấy khoá. Tiến trình giữ khoá chết đột ngột → `WAIT_ABANDONED`, người chờ kế tiếp chạy tiếp.

**Phân chia việc giữa Core và platform:**

| Thao tác | Core (JobQueue) | Platform (`IFileSystem`) |
|---|---|---|
| Copy | Duyệt cây thư mục, tạo thư mục đích, hỏi xung đột, đếm tiến độ | `Copy` **một file**, gọi `IProgressSink` giữa các chunk |
| Move cùng volume | Thử `Move` cả file/thư mục (rename) | `Move`; khác volume → `NotSupported` |
| Move khác volume, hoặc rename bị xung đột | Copy từng file rồi xoá nguồn; chỉ xoá thư mục nguồn khi **mọi** file bên trong đã chuyển thành công | `Copy`, `Delete` |
| Trash | Cả lô qua `TrashMany`; mục `NotSupported` hỏi chung một lần (`ConflictRequest::itemCount`, Overwrite = xoá vĩnh viễn), lỗi khác hỏi Thử lại / Bỏ qua từng mục | `TrashMany`, `Trash`, `Delete` |
| Delete | Liệt kê trước (tổng số mục), xoá từng mục con trước thư mục; mục bị bỏ qua giữ lại các thư mục chứa nó; không đi vào symlink/junction | `Enumerate`, `Delete` |
| Rename (hoàn tác) | Mỗi `sources[i]` thành `targets[i]` (cùng thư mục); trùng tên hỏi như copy, Replace thư mục → lỗi thay vì hỏi lại | `Rename`; Replace = `Move` ghi đè |
| Restore (hoàn tác) | Mỗi mục từ Thùng rác về `targets[i]`, tạo lại thư mục cha đã mất; trùng tên hỏi như copy | `RestoreFromTrash` |

**Quy tắc:**
- Copy vào chính thư mục chứa nó → tự đặt tên `tên (2).ext`. Copy/move thư mục vào chính nó hoặc thư mục con → lỗi `InvalidName`.
- Thư mục đích đã tồn tại → gộp (merge); xung đột chỉ xét ở mức file.
- `InUse` / `NetworkUnavailable` → tự thử lại 3 lần (100, 200, 400ms) trước khi hỏi.
- Xung đột tên: UI chọn Overwrite / Rename / Skip / CancelJob. Lỗi khác: Retry / Skip / CancelJob. `applyToAll` lưu riêng cho hai loại.
- Không đặt `ConflictHandler` → xung đột và lỗi tính là file lỗi.
- Kết thúc: `Cancelled` nếu bị huỷ; `Failed` nếu `filesFailed > 0`; còn lại `Completed` (file người dùng chọn bỏ qua đếm ở `filesSkipped`).
- Thư mục không tạo được → mọi thứ bên trong bị bỏ qua.

- **Liên kết** (symlink file, symlink thư mục, junction — `EntryFlag_Symlink`, platform chỉ gắn cho liên kết tên): luôn là mục lá, không bao giờ đi vào trong. Copy/move khác volume tạo lại liên kết ở đích (`IFileSystem::CopyLink`) rồi (move) gỡ liên kết nguồn — nội dung nơi nó trỏ tới không bị copy hay xoá. Ghi đè liên kết = xoá đích rồi tạo lại.

- `JobRequest::targets` (không rỗng): đích đầy đủ của từng nguồn thay cho `targetDir` — Move hoàn tác đưa mỗi mục về đúng thư mục và tên cũ. Kết thúc job, `FinishedHandler` (UI thread) nhận `JobResult::items`: mục gốc đã xong trọn vẹn và chỗ nó nằm bây giờ (tên "(2)" nếu chọn Keep both; Trash: chỗ trong Thùng rác do `ITrashSink::OnItemTrashedAs` báo). Thư mục gộp vào thư mục có sẵn không được báo.
- **Hoàn tác (Ctrl+Z):** `AppController` ghi `UndoHistory` (core/UndoHistory.h, tối đa 32 thao tác như Explorer từ Vista, mỗi cửa sổ một lịch sử, mất khi đóng) từ Move, Trash và đổi tên; `Undo` chạy ngược lại bằng job Move / Rename / Restore, lần lượt theo thứ tự bấm, xong thì chọn các mục vừa trả về. Copy, xoá vĩnh viễn, tạo thư mục và thao tác chạy bằng hộp thoại Windows (`windowsFileDialogs`) không được ghi.

**Chưa có:** Redo (Ctrl+Y); hoàn tác copy / tạo thư mục; kiểm tra dung lượng trống trước khi copy; giữ thuộc tính/thời gian của thư mục.

---

## 10. Xử lý lỗi

**[QĐ-6] Không dùng exception xuyên biên giới Core ↔ Platform. Dùng `Result<T>`.**

```cpp
enum class FsErrorCode {
    NotFound, AccessDenied, InUse, AlreadyExists, DiskFull,
    PathTooLong, InvalidName, NotSupported, NetworkUnavailable,
    Cancelled, Unknown
};

struct FsError {
    FsErrorCode code;
    Path        path;          // file gây lỗi
    int64_t     nativeCode;    // GetLastError() / errno / NSError.code — để log
    Utf8        nativeMessage; // đã dịch sang UTF-8 bởi platform
};

template <class T> using Result = Expected<T, FsError>;   // tự viết hoặc tl::expected (vcpkg)
```

(`std::expected` là C++23; dự án đang ở C++20 nên dùng bản tự viết hoặc `tl::expected`.)

Nguyên tắc:
- Platform ánh xạ mã lỗi native sang `FsErrorCode`; Core chỉ ra quyết định dựa trên `code`.
- Liệt kê thư mục lỗi một phần (một vài file không đọc được) vẫn trả snapshot, kèm `partialError`.
- Lỗi trong job: theo `code` → tự thử lại (`InUse`, `NetworkUnavailable`: 3 lần, backoff), hỏi người dùng, hoặc fail.
- Exception chỉ dùng cho lỗi lập trình/hết bộ nhớ; bắt ở biên của mỗi worker và ghi log.

---

## 11. Rendering

- **Danh sách ảo hoá:** chỉ vẽ các hàng đang hiển thị (`scrollTopIndex` … `+ visibleRows`). Chi phí vẽ không phụ thuộc số file.
- **Render theo yêu cầu**, không vẽ liên tục: frame chỉ vẽ khi có `RequestRender`, khi đang cuộn có quán tính, hoặc khi có job đang chạy (giới hạn ~10 fps cho thanh tiến độ).
- **Win:** `ID2D1DeviceContext` + swap chain flip model (`DXGI_SWAP_EFFECT_FLIP_DISCARD`), DirectWrite cache `IDWriteTextLayout` cho các tên đang hiển thị. Xử lý mất thiết bị (`D2DERR_RECREATE_TARGET`).
- **Mac:** `NSView` layer-backed; ưu tiên CoreAnimation/CoreText. Chỉ chuyển sang Metal nếu đo thấy chưa đủ — ghi lại số liệu đo khi quyết định.
- **HiDPI / nhiều màn hình:** layout tính bằng DIP/point; đổi DPI (`WM_DPICHANGED` / `viewDidChangeBackingProperties`) thì xoá cache text và icon.
- **Icon:** cache 2 tầng — theo `iconClass` (phần mở rộng, dùng chung) và theo đường dẫn (thumbnail, `.exe`, `.app`, có icon riêng). Hàng chưa có icon dùng icon mặc định, không chặn frame.

### 11.1 UI Windows ([src/ui/win32](../src/ui/win32))

| File | Vai trò |
|---|---|
| `WinMain.cpp` | Điểm vào: mỗi lần mở là một instance riêng; `--wine-agent` chạy tiến trình nền bắt Win+E; `OleInitialize` (STA), vòng lặp thông điệp |
| `WinEAgent` | Tiến trình nền (cùng exe, `--wine-agent`, cửa sổ message-only): hook `WH_KEYBOARD_LL` nuốt Win+E, gửi phím mặt nạ `0xE8` để Start không bật, chạy instance mới với `--win-e`. Đăng ký `HKCU\…\Run\ExplorerPlus.WinE` khi bật Win+E trong Cài đặt (Windows 11 mới bỏ qua khoá `opennewwindow`) |
| `MainWindow.cpp` | Vòng đời (tạo, đóng, chạy nền, huỷ), áp dụng Cài đặt, lưu phiên, khung cửa sổ tự vẽ, window proc, tra cứu chung (`ActiveTab`, `SelectedPaths`...) |
| `MainWindowInput.cpp` | Chuột, bàn phím, khung chọn (marquee), chọn mục, cuộn |
| `MainWindowCommands.cpp` | Lệnh: mở, copy/move sang panel kia, xoá, đổi tên, tạo thư mục, ô địa chỉ (sửa, menu ›), mở Tìm kiếm / Tìm nhanh, bật/tắt (ẩn, đuôi, xem trước, hai panel), cây This PC ở sidebar, clipboard, hộp thoại (`TaskDialog`, xung đột) |
| `MainWindowTabs.cpp` | Tab: kéo tab (đổi chỗ, sang panel kia, gộp / tách cửa sổ), menu tab, danh sách tab, mở / đóng tab |
| `MainWindowDragDrop.cpp` | Kéo-thả file (OLE): nơi thả, hiệu ứng, spring-load, thả từ nguồn chưa có đường dẫn |
| `MainWindowMenus.cpp` | Menu chuột phải (gọn / Explorer đầy đủ) cho mục, vùng trống, sidebar; menu kiểu xem, lịch sử, cột; giải nén, Eject / Format ổ, Terminal |
| `MainWindowPreview.cpp` | Panel xem trước: đọc văn bản / SVG trên luồng nền, phát media, chọn / copy văn bản |
| `MainWindowSearch.cpp` | Ô tìm kiếm của panel (§11.4): bố cục, vẽ, chuột / bàn phím, menu lọc, lệnh trên kết quả; `SearchEdit` là ô nhập (EDIT trong popup, như `InlineEdit`) |
| `MainWindowSettings.cpp` | `folders.txt` (sort theo thư mục), `settings.txt` (cài đặt dùng chung), lọc Gần đây, workspaces, jump list |
| `MainWindowPaint.cpp` | Bố cục (DIP), vẽ, hit-test |
| `MainWindowInternal.h` | Hằng số (timer, thông điệp riêng) và hàm tiện ích dùng chung giữa các file `MainWindow*.cpp` (namespace `mainwindow`) |

Quy tắc khi thêm tính năng vào `MainWindow`: khai báo trong `MainWindow.h`, phần thân đặt vào file theo chủ đề ở bảng trên; tính năng lớn có trạng thái riêng (ví dụ ô tìm kiếm của panel) thì tách thành file `MainWindow<TênTínhNăng>.cpp` riêng hoặc lớp riêng, `MainWindow.cpp` chỉ còn phần nối vào window proc. Hàm tiện ích cần ở nhiều file thì đưa vào `MainWindowInternal.h`, không chép lại.
| `D2DRenderer` | D3D11 + `IDXGISwapChain1` flip model + `ID2D1DeviceContext`; WARP khi không có GPU; tự tạo lại khi mất thiết bị |
| `Win32AppHost` | `PostToUI` = hàng đợi + `PostMessage(WM_APP+1)`; `RequestRender` gộp bằng `InvalidateRect` |
| `IconCache` | Luồng STA riêng; cache icon theo `iconClass` / đường dẫn, thumbnail, overlay — mỗi loại nhiều cỡ px; icon/overlay ưu tiên trước thumbnail; tạo lại bitmap GPU theo `DeviceGeneration()` |
| `ShellWindowRegistration` | Đăng ký cửa sổ vào `IShellWindows` (`RegisterPending` + `Register`, `OnNavigate` khi tab đang mở sang thư mục khác) với một đối tượng COM giả cửa sổ Explorer: `IWebBrowser2` (`get_HWND`, `get_Document` = chính nó) → `IServiceProvider` → `IShellBrowser::QueryActiveShellView` → `IShellView::SelectItem`. Nhờ vậy `SHOpenFolderAndSelectItems` (Show in folder của trình duyệt) tìm thấy cửa sổ và chọn được file; không đăng ký thì app chỉ nhận đường dẫn thư mục. PIDL của thư mục dựng bằng `SHParseDisplayName` trên luồng nền (PIDL "đơn giản" không khớp khi Shell so vị trí) |
| `InlineEdit` | EDIT control thật đặt đè lên (đổi tên, tạo thư mục, sửa đường dẫn) → có IME, Ctrl+Z, clipboard. Nằm trong **popup top-level** do cửa sổ chính sở hữu, không phải cửa sổ con: swap chain flip model che mất cửa sổ con GDI. Cửa sổ chính giữ trạng thái active khi popup có focus (`WM_ACTIVATE`/`WM_NCACTIVATE`), huỷ ô khi cửa sổ di chuyển/đổi cỡ |
| `SettingsDialog` | Màn Cài đặt (Ctrl+, hoặc nút ⚙ góc phải toolbar): hộp thoại Win32 dựng từ template trong bộ nhớ. Win+E mở app (ghi đè `HKCU\…\CLSID\{52205fd8-…}\shell\opennewwindow\command` + đăng ký `WinEAgent`, tắt = xoá khoá ghi đè, nhận diện khoá do app khác để lại và exe không còn tồn tại), menu chuột phải "Mở bằng ExplorerPlus" (`Directory`, `Drive`, `Directory\Background`), hỏi trước khi vào Thùng rác (`confirmTrash=` trong `settings.txt`). Chỉ ghi HKCU. Bảy thẻ: General, Windows integration, View, Recent, Workspaces, Taskbar (§11.2), Menu (bật/tắt từng lệnh riêng của app trong menu chuột phải: tab mới, panel kia, ghim Quick access / sidebar, jump list, Copy as path, Open in Terminal, nén ZIP, giải nén — `menuItems=` bitmask `kMenu*` trong `settings.txt`; áp dụng cho menu gọn, các lệnh app thêm lên đầu menu Explorer đầy đủ và menu vùng trống) |
| `ConflictDialog` | Hộp thoại trùng tên của chế độ hộp thoại riêng: hai mục cạnh nhau (icon Shell 48 px, kích thước, ngày sửa, nhãn Newer/Older · Larger/Smaller), Replace (Merge với thư mục) / Keep both / Skip / Cancel, "áp dụng cho tất cả". Lỗi khác vẫn dùng TaskDialog |
| `ShellFileOperation` | Chế độ hộp thoại Windows (Cài đặt → File operations, `fileDialogs=windows` trong `settings.txt`): `IFileOperation` trên luồng STA riêng, hộp thoại không có cửa sổ chủ; `SubmitJob` rẽ nhánh sang đây thay vì `JobQueue`. `StartExtract` (giải nén) luôn chạy ở đây, kể cả khi đang dùng hộp thoại riêng — `JobQueue` không đọc được file nén |
| `ProgressDialog` | Hộp thoại tiến độ của chế độ hộp thoại riêng: hiện khi job chạy quá 0,3 giây (không lấy focus), mỗi job một dòng ("Moving 3 items from A to B", thanh tiến độ / marquee khi đang đếm, dung lượng · tốc độ · thời gian còn lại, file đang xử lý, Pause/Resume, Cancel), tự đóng khi hết job; thanh đáy cửa sổ chỉ còn kết quả (xong / lỗi). Đóng cửa sổ chính khi còn thao tác: hỏi (mặc định "chạy tiếp ở nền"), ẩn cửa sổ chính, hộp thoại chuyển sang chế độ nền (nút taskbar, ghi chú); xong hết thì tiến trình tự thoát. Kèm `ShutdownBlockReasonCreate` khi đăng xuất / tắt máy. Thao tác bằng hộp thoại Windows không huỷ được từ ngoài, app luôn chờ chúng |
| `DialogTemplate.h` | Dựng template hộp thoại trong bộ nhớ (dùng chung cho Cài đặt, xung đột, tiến độ) |
| `ShellIntegration` | Menu chuột phải của Explorer (`IContextMenu2/3`), clipboard `CF_HDROP` tương thích Explorer, `SetClipboardText`, nén ZIP (`CLSID_ZFSendToTarget`) và giải nén (`ExtractArchive`: bind file nén thành thư mục Shell rồi `IFileOperation::CopyItems`) |
| `DragDrop` | Kéo-thả OLE: `StartFileDrag` (`SHCreateDataObject` + `SHDoDragDrop`), `DropTarget` (`IDropTarget` + `IDropTargetHelper` cho ảnh kéo). Data object không đọc được `CF_HDROP` lúc `DragEnter` (WinRAR / 7-Zip chỉ dựng nội dung khi thả, file ảo `CFSTR_FILEDESCRIPTOR` + `CFSTR_FILECONTENTS`, danh sách PIDL) được chuyển cho `IDropTarget` của chính thư mục đích (`FolderDropTarget`: `IShellItem::BindToHandler(BHID_SFUIObject)`) — Shell lấy nội dung, hiện tiến trình, xử lý trùng tên y như khi thả vào cửa sổ Explorer |
| `app.rc` / `app.ico` | Icon ứng dụng (sinh bằng `tools/make-app-icon.ps1`) |
| `Session` | Bố cục RIÊNG của cửa sổ: tab, panel đang hoạt động, vị trí, kiểu xem, cột → `%APPDATA%\ExplorerPlus\session.txt` (ghi file tạm rồi thay thế; cửa sổ đóng sau cùng thắng) |
| `Settings` | Dữ liệu DÙNG CHUNG mọi cửa sổ: Cài đặt, thư mục ghim, mục Gần đây đã ẩn, jump list, mục menu chuột phải → `settings.txt`. Mỗi thay đổi đọc lại file → sửa đúng phần đổi → ghi (named mutex `Local\ExplorerPlus.Settings`) → báo `ExplorerPlus.SettingsChanged`. Lần đầu chạy bản mới: chuyển từ các khoá cũ trong `session.txt`. Cùng file này còn đọc/ghi `folders.txt` — thiết lập theo từng thư mục (`persist/FolderPrefs.h`, mutex riêng `Local\ExplorerPlus.Folders`) và `usage.txt` — file đã mở từ app cho Tìm nhanh Ctrl+F (cùng mục Gần đây) (`persist/FileUsage.h`, mutex `Local\ExplorerPlus.Usage`, ghi ngay mỗi lần mở file) |
| `Workspaces` | Workspace = bộ tab đặt tên (§11.2): `WorkspaceStore` đọc/ghi `workspaces.txt` (dùng chung mọi cửa sổ), thông điệp `ExplorerPlus.WorkspacesChanged`, hộp thoại nhập tên `PromptText` |
| `JumpList` | Jump list của nút taskbar (§11.2): `ICustomDestinationList`, mỗi mục là `IShellLink` tới chính exe kèm tham số; tác vụ "New window" |
| `BackgroundRunner` | Luồng STA cho việc lẻ có thể chặn: đổi tên, tạo thư mục, `ShellExecuteEx` |
| `app.manifest` | Common Controls v6, PerMonitorV2 DPI, `longPathAware`, code page UTF-8 |

**Bố cục** (xem sơ đồ ở đầu [MainWindow.h](../src/ui/win32/MainWindow.h)):
- **Thanh tiêu đề tự vẽ chứa tab.** `WM_NCCALCSIZE` bỏ thanh tiêu đề chuẩn nhưng giữ viền trái/phải/dưới của Windows (bóng đổ, kéo đổi cỡ, góc bo Windows 11). `WM_NCHITTEST` trả `HTCAPTION` cho vùng trống (kéo, nháy đúp phóng to, chuột phải ra menu hệ thống), `HTMAXBUTTON` cho nút phóng to để Windows 11 hiện Snap Layouts, `HTTOP` cho mép trên. Góc trái chỉ có icon ứng dụng (vẽ bằng D2D, cùng hình với `app.ico`); rê chuột hiện tooltip "ExplorerPlus"; `WM_NCHITTEST` trả `HTSYSMENU` (bấm: menu hệ thống, nháy đúp: đóng). Glyph nút dùng Segoe Fluent Icons (Win11) hoặc Segoe MDL2 Assets (Win10).
- **Sidebar** (Ctrl+B) chia 4 mục, bấm tiêu đề để thu gọn/mở rộng (trạng thái lưu trong phiên, `sidebarCollapsed=` bitmask): *Truy cập nhanh* = thư mục quen thuộc (`IEnvironment::KnownPlaces`, tên theo ngôn ngữ Windows); *Đã ghim* = thư mục người dùng ghim (`settings.txt`, dùng chung mọi cửa sổ); *Gần đây* (mặc định thu gọn) = `IEnvironment::RecentItems(15)`, bấm file thì mở thư mục chứa và chọn sẵn file; *Máy tính* = ổ đĩa (`IEnvironment::Drives`) kèm thanh dung lượng; *Workspaces* (khi bật trong Cài đặt) = các bộ tab đã lưu, xem §11.2. Lấy trên luồng nền, làm mới khi cắm/rút thiết bị (`WM_DEVICECHANGE`), khi bấm Làm mới và mỗi 30 giây. Mục bấm được có con trỏ bàn tay.
- **Một panel là mặc định.** Panel thứ hai bật bằng nút trên thanh tiêu đề hoặc Ctrl+\\. Khi bật, thanh tiêu đề chia theo đường chia panel: tab của panel nào nằm ngay trên panel đó. Ở chế độ một panel, Shift+F5/F6 mở panel thứ hai để chọn nơi đến. Tab của panel trái bắt đầu ngay sau icon ứng dụng. Đóng tab cuối của panel trái (nút × hoặc Ctrl+W) → đóng ứng dụng; của panel phải → tắt chế độ hai panel.
- **Tab thiếu chỗ** co tới `kTabMinW`, sau đó chỉ vẽ một đoạn tab liên tiếp (`tabFirst_`), hai đầu có nút ‹ › (`HitKind::TabScroll`) dời đoạn đó một tab. Bình thường đoạn tab luôn chứa tab đang mở; sau khi bấm ‹ › thì `tabScrollPin_` ghi tab đang mở lúc đó và `ComputeLayout` không kéo đoạn tab về nó cho tới khi tab đang mở đổi. Nút "N ⌄" liệt kê mọi tab.
- Mỗi panel có hàng điều hướng: Back / Forward / Lên / ô địa chỉ (nút Làm mới nằm trong ô, sát mép phải như Explorer). **Ô địa chỉ** giống Explorer: chia đoạn `gốc › a › b ›`; bấm một đoạn để lên cấp đó, bấm › để chọn thư mục con (liệt kê trên luồng nền, tối đa 60 mục), thiếu chỗ thì các đoạn đầu gom vào nút «; bấm vùng trống / F4 / Ctrl+L / Alt+D để sửa (ô EDIT thật, đã bôi đen sẵn); chuột phải: "Sao chép địa chỉ", "Sửa địa chỉ". **Chuột phải** vào Back/Forward hiện danh sách lịch sử (tối đa 20 mục, chỉ tên thư mục / tên ổ đĩa); chọn mục nào thì nhảy thẳng tới đó (`TabManager::GoBack/GoForward(id, steps)` — các mục bị nhảy qua chuyển sang ngăn bên kia đúng thứ tự). Nút Back/Forward bên hông chuột (`WM_XBUTTONUP`) và phím media (`WM_APPCOMMAND`) cũng điều hướng.
- **Đường kẻ** ngăn thanh tab với phần dưới; chừa khoảng trống dưới tab đang mở để tab nối liền toolbar.
- **Toolbar** (dưới thanh tab, chỉ icon, tên + phím tắt + trạng thái nằm trong tooltip): Thư mục mới | Cắt / Copy / Dán / Đổi tên / Xoá (tự mờ khi không dùng được) | Kiểu xem ▾ (icon của kiểu đang chọn), Đuôi file, File ẩn, Xem trước. Tooltip dùng chung `TooltipFor` (toolbar, icon app, nút điều hướng), kẹp trong mép cửa sổ.
- **Kéo-thả** giữa hai panel, với Explorer và Desktop. Nơi thả: thư mục trong danh sách, vùng trống của panel, tab, đoạn ô địa chỉ, mục sidebar là thư mục/ổ. Hiệu ứng giống Explorer: Ctrl → copy, Shift → di chuyển, Alt → copy; không giữ phím: cùng ổ → di chuyển, khác ổ → copy; thả vào chính nó / thư mục con → cấm. Thả vào app tạo job của `JobQueue`; di chuyển báo cho nguồn là "optimized move" (`CFSTR_PERFORMEDDROPEFFECT` = NONE, trả NONE) để Explorer không xoá file gốc. Bấm vào mục đã chọn rồi kéo → kéo cả nhóm.
  - Nguồn **chưa có đường dẫn lúc kéo** (file bên trong WinRAR / 7-Zip, đính kèm mail, ảnh từ trình duyệt): app không đọc được `CF_HDROP` nên chỉ xác định thư mục nhận (`ShellDropFolder` — vẫn tô sáng nơi thả và spring-load), rồi giao `DragEnter` / `DragOver` / `Drop` cho `IDropTarget` của thư mục đó. Việc copy, tiến trình và trùng tên là của Shell, không đi qua `JobQueue`.
- **Kiểu xem** (dùng chung cho mọi tab, lưu trong phiên): Chi tiết, Danh sách (xếp theo cột, cuộn ngang), Biểu tượng nhỏ (lưới), Biểu tượng lớn (lưới 64px, thumbnail cho ảnh/video/PDF). Một lớp lưới chung (`ItemRect` / `IndexAt`, "dòng" = hàng hoặc cột) phục vụ vẽ, hit-test, phím mũi tên và cuộn cho cả 4 kiểu.
- **Cột** Tên / Kích thước / Ngày sửa kéo đổi độ rộng được (mép phải tiêu đề cột); nháy đúp mép cột Tên để vừa tên dài nhất. Độ rộng lưu trong phiên. Nền chọn / hover của một hàng ở chế độ Chi tiết trùng đúng cụm cột đang hiện (`RowFillRect`), nên chữ ở cột cuối không dính mép khung và khung phủ đúng phần bấm được của hàng (bên phải cột cuối là chỗ trống).
- **Kiểu sắp xếp riêng theo từng thư mục** (bấm tiêu đề cột): lưu ở `folders.txt` (dùng chung mọi cửa sổ, `persist/FolderPrefs.h`). `TabManager` hỏi `TabManagerOptions::sortForFolder` mỗi khi tab đi tới thư mục khác (không hỏi lại khi Refresh), nên lần vẽ đầu đã đúng thứ tự; thư mục chưa có thiết lập riêng dùng mặc định (Tên tăng, thư mục trước) như Explorer. Danh sách là cache có giới hạn 500 mục: thư mục được ghi nhận ngay từ lần đầu mở (số lần mở gộp trong bộ nhớ, chỉ ghi khi đóng cửa sổ hoặc khi có thay đổi khác), và khi đầy thì `Prune` giữ lại Quick access + thư mục đã ghim, rồi tới các thư mục hay dùng / dùng gần đây nhất.
- **Mục đang bị cắt** (Ctrl+X ở app này hoặc ở Explorer) vẽ mờ (icon + chữ, `kCutOpacity`). Dấu mờ theo clipboard của hệ thống: `AddClipboardFormatListener` → `WM_CLIPBOARDUPDATE` đọc lại (`ReadCutMarks`), Esc bỏ dấu.
- **Overlay của Shell** (Dropbox, OneDrive, shortcut...): `IIconProvider::GetOverlayIndex` (`SHGFI_OVERLAYINDEX`, gọi shell extension của hãng thứ ba → chỉ trên luồng nền) + `GetOverlayImage`; hỏi lại mỗi 15 giây để cập nhật trạng thái đồng bộ.
- **Panel xem trước** (Alt+P): kéo vạch chia để đổi độ rộng (200 DIP tới 60% cửa sổ, nháy đúp → 300; lưu trong phiên `previewWidth=`). Ảnh/video/PDF → thumbnail lớn; không có thumbnail → đọc 32 KB đầu file trên luồng nền và hiện văn bản (UTF-16 có BOM, UTF-8, hoặc mã ANSI); file nhị phân → icon lớn. Kèm loại, kích thước, ngày sửa; chọn nhiều mục → tổng số và dung lượng.
- Icon lớn: loại file không có icon 256px thì Windows trả icon 48px nằm ở góc khung 256px — `Win32IconProvider` phát hiện và dùng bản 48px.

Khác với thiết kế ban đầu: chưa cache `IDWriteTextLayout` (đang `DrawText` trực tiếp cho các hàng hiển thị — đủ nhanh ở mức hiện tại, cần đo với thư mục lớn); `MainWindow` giữ một `AppController` ([core/AppController.h](../src/core/AppController.h)): nó sở hữu `VirtualFS`, `TabManager`, `JobQueue` và các lệnh không cần UI (copy/move/xoá, tạo thư mục, đổi tên, chọn mục khi nó xuất hiện). Quy tắc thuần cũng đã ở Core: chọn mục (`Selection`), tên file (`FileNames`), nhận dạng file nén (`Archive`), kéo-thả (`DropPolicy`), lọc Gần đây (`RecentFilter`), định dạng session / settings / folders / workspaces (`persist/`). UI còn: cửa sổ, input, bố cục, vẽ, hộp thoại, OLE, clipboard, menu Shell, đọc/ghi file cấu hình.

**Phím tắt**

| Phím | Lệnh |
|---|---|
| ↑ ↓ PgUp PgDn Home End (+Shift: chọn dải) | Di chuyển con trỏ |
| ← / → / Tab | Chọn panel trái / phải / đổi panel (khi bật hai panel) |
| Ctrl+\\ | Bật/tắt panel thứ hai |
| Ctrl+B | Ẩn/hiện sidebar |
| Alt+P | Ẩn/hiện panel xem trước |
| Ctrl+Shift+1 / 2 / 3 / 4 | Biểu tượng lớn / nhỏ / Danh sách / Chi tiết |
| Nút bên hông chuột, phím Back/Forward | Back / Forward |
| Enter, nháy đúp | Mở thư mục / mở file bằng ứng dụng mặc định |
| Backspace, Alt+↑ | Lên thư mục cha |
| Alt+← / Alt+→ | Back / Forward |
| F2 | Đổi tên (bôi sẵn phần tên, không gồm đuôi; bỏ khoảng trắng đầu/cuối và dấu chấm cuối như Explorer) |
| F4, Ctrl+L, Alt+D, bấm vùng trống ô địa chỉ | Sửa đường dẫn (hỗ trợ `%USERPROFILE%`...) |
| Kéo-thả (+Ctrl / +Shift) | Mặc định: cùng ổ di chuyển, khác ổ copy; Ctrl: copy; Shift: di chuyển |
| Shift+F5 / F6 | Copy / di chuyển sang panel kia (có xác nhận); một panel → mở panel thứ hai |
| F7, Ctrl+Shift+N | Thư mục mới |
| Del / Shift+Del | Vào Thùng rác (hỏi trước, tắt được trong Cài đặt) / xoá vĩnh viễn (luôn hỏi) |
| Ctrl+C / Ctrl+X / Ctrl+V | Clipboard, dùng chung với Explorer |
| Ctrl+Z | Hoàn tác di chuyển / đổi tên / xoá vào Thùng rác gần nhất (tối đa 32 bước) |
| Ctrl+A, Esc | Chọn tất cả, bỏ chọn |
| Ctrl+T / Ctrl+W / Ctrl+Tab | Tab mới / đóng tab / chuyển tab |
| F5, Ctrl+R | Làm mới |
| Ctrl+, | Cài đặt |
| Ctrl+H | Hiện/ẩn file ẩn |
| Gõ chữ | Nhảy tới tên bắt đầu bằng chuỗi vừa gõ |
| Chuột giữa | Đóng tab; mở thư mục ở tab mới |
| Chuột phải / phím Menu | Menu Explorer cho mục đang chọn; menu riêng cho vùng trống (có "Ghim vào sidebar", "Sao chép địa chỉ"), cho ô địa chỉ và cho mục sidebar (mở tab mới, mở ở panel kia, bỏ ghim; file Gần đây: mở file, mở thư mục chứa, mở trong Explorer) |

**Đã kiểm tra bằng cách chạy app thật** (gửi phím/chuột và chụp cửa sổ): liệt kê + icon, sắp xếp tự nhiên, sửa đường dẫn, F5 + hộp thoại xác nhận, xung đột tên → "Giữ cả hai", F2, F7, thư mục đang mở bị xoá → banner → "Lên thư mục cha", lưu/khôi phục phiên, single instance chuyển đường dẫn.

Vòng 3 (chụp cửa sổ): icon app, toolbar chỉ icon, ô địa chỉ chia đoạn và nút « với đường dẫn dài, sidebar 4 mục (thu gọn/mở rộng, Gần đây có dữ liệu), khôi phục `previewWidth` / `sidebarCollapsed` từ phiên.

**Chưa có / chưa kiểm tra:** Workspaces và jump list (§11.2 — mới build + test core/platform, chưa chạy thử bằng tay); kéo-thả, kéo vạch chia xem trước, menu › / « của ô địa chỉ, menu con của menu gọn (rê chuột / bàn phím), tooltip, con trỏ bàn tay (có code, cần thử bằng tay vì là vòng lặp modal hoặc cần chuột thật); kéo thanh chia hai panel / sidebar; kéo-thả tạo shortcut (Alt); thả file từ WinRAR / 7-Zip / mail (đi qua `IDropTarget` của thư mục đích — mới build, cần thử bằng tay); kiểu xem riêng cho từng thư mục (hiện dùng chung — chỉ kiểu sắp xếp là riêng theo thư mục); preview handler thật của Windows (Office, PDF dạng trang) — hiện chỉ thumbnail + văn bản; ô lọc nhanh; chế độ tối (có code theo cài đặt Windows nhưng chưa chạy thử); xoá vào Thùng rác qua app (cố ý không chạy thử để không ghi vào Thùng rác thật); hiệu năng với thư mục 100k file chưa đo theo §13; trình đọc màn hình (UI Automation) chưa hỗ trợ.

### 11.2 Workspaces và jump list của taskbar

**Workspace** = một bộ tab đặt tên (cả hai panel, kèm tab đang mở của mỗi panel), mở lại bằng một cú bấm.

| | |
|---|---|
| Dữ liệu | `WorkspaceStore` ([Workspaces.h](../src/ui/win32/Workspaces.h)): danh sách có thứ tự, mỗi mục `id` ổn định (dùng cho `--workspace=<id>`), tên, `enabled`, danh sách `SessionTab`. |
| Lưu trữ | File riêng `%APPDATA%\ExplorerPlus\workspaces.txt` (`nextId=`, `workspace=<id>,<bật>,<tên>`, rồi các dòng `tab=` như `session.txt`). **Không** nằm trong file phiên: mỗi cửa sổ là một tiến trình và ghi đè `session.txt` khi đóng, nên workspace lưu trong đó sẽ bị bản cũ của cửa sổ khác đè mất. Mỗi thay đổi: đọc lại file → sửa → ghi (file tạm rồi thay thế) → `PostMessage(ExplorerPlus.WorkspacesChanged)` cho các cửa sổ khác đọc lại. |
| Cài đặt (phiên) | `workspaces=` bật/tắt tính năng (ẩn mục sidebar và nút lưu), `workspaceMaxTabs=` (1–50, mặc định 20). Thẻ *Workspaces* trong Cài đặt: hai tuỳ chọn trên + ListView có ô tick (bật/tắt từng workspace), Move up/down, Delete. |
| Lưu | Nút 💾 trên thanh tab (trái nút hai panel): chưa có workspace → hỏi tên ngay; có rồi → menu "Save tabs as a new workspace…" / "Update "X"" (✓ = workspace đang mở trong cửa sổ này) / "Manage workspaces…". Quá giới hạn tab thì chỉ lưu N tab đầu (trái trước, phải sau) và báo. Trùng tên → hỏi thay thế. |
| Mở | Sidebar, mục *Workspaces* (giữa *Pinned* và *Recent*; chỉ workspace đang bật; số tab ở mép phải, icon màu nhấn = workspace hiện tại; tooltip liệt kê thư mục). Bấm → thêm các tab vào cửa sổ này (tab trùng thư mục dùng lại, bật hai panel nếu workspace có tab bên phải). Chuột giữa / chuột phải → "Open in new window": tiến trình mới `--new-window --workspace=<id> --rect=…` chỉ có tab của workspace. Chuột phải còn có Update, Rename…, Hide from sidebar, Delete…, Manage workspaces…. |

Mục mới của sidebar dùng bit `kSectionWorkspaces = 4` (thêm vào cuối enum vì `sidebarCollapsed=` là bitmask đã lưu).

**Jump list** ([JumpList.h](../src/ui/win32/JumpList.h)) — chuột phải nút app trên taskbar:

- Nhóm (thẻ *Taskbar* trong Cài đặt, `jumpList=` bitmask `kJump*`): *Pinned* (thư mục ghim ở sidebar), *Workspaces* (đang bật), *Quick access*, *My shortcuts* (danh sách riêng `jumpShortcut=` trong phiên; thêm / bỏ / sắp xếp trong Cài đặt, hoặc chuột phải thư mục → "Add to taskbar jump list" ở menu gọn, menu cổ điển, menu sidebar và menu nền thư mục). Mặc định: Pinned + Workspaces + My shortcuts. Tác vụ cố định "New window".
- Mỗi mục là `IShellLink` tới chính exe: thư mục → tham số là đường dẫn (giống "Open with ExplorerPlus"); workspace → `--new-window --workspace=<id>`.
- Dựng lại (`MainWindow::UpdateJumpListNow`) khi khởi động, sau mỗi lần nạp Quick access (30 giây/lần), khi ghim/bỏ ghim, đổi workspace, đổi Cài đặt — chỉ khi nội dung khác lần trước (so chuỗi chữ ký). Mục người dùng gỡ khỏi jump list (`BeginList` trả về) bị bỏ qua trong lần dựng đó; nếu là mục của *My shortcuts* thì bỏ luôn khỏi danh sách.
- Không đặt AppUserModelID riêng (giữ ID mặc định theo đường dẫn exe) để không tách nút taskbar / mục ghim sẵn có của người dùng. Nhiều cửa sổ cùng dựng jump list: cửa sổ dựng sau cùng thắng (nhóm *Pinned* lấy theo cửa sổ đó).

### 11.3 Platform và UI macOS ([src/platform/macos](../src/platform/macos), [src/ui/macos](../src/ui/macos))

Trạng thái: đã viết, **chưa biên dịch / chạy trên máy Mac**. Tính năng so với Windows: [GUIDE/compatibility/README.md](../GUIDE/compatibility/README.md).

**Platform** (Objective-C++, ARC):

| File | Vai trò |
|---|---|
| `MacUtil` | errno → `FsErrorCode`; `PathKeyOf` (gập hoa/thường + NFD, như APFS); `SortKeyFor` (hai tầng: bỏ dấu rồi có dấu, dãy số mã hoá theo độ dài → `memcmp` cho thứ tự kiểu Finder); `iconClass`; nhận diện bundle; thư mục ảo `mac:computer` / `mac:tag:<tên>`; `ReadWholeFile` / `WriteFileAtomic` |
| `MacFileSystem` | `readdir` + `fstatat` (bundle báo là file có `EntryFlag_Package`; symlink tới thư mục có cả `Symlink` và `Directory`); `copyfile()` có clone APFS, giữ xattr / ACL / tag, tiến độ + huỷ qua callback; ghi đè = copy ra tên tạm rồi `rename`; `renamex_np(RENAME_EXCL)`; Thùng rác = `-[NSFileManager trashItemAtURL:]`; xoá đệ quy không đi theo symlink, gỡ cờ khoá `uchg`; `GetVolume`: `statfs`, lane theo đĩa vật lý (`/dev/disk3s1` → `disk3`), ổ mạng mỗi share một lane |
| `MacWatcher` | Một `FSEventStream` (`FileEvents`, `WatchRoot`) mỗi thư mục, chung một dispatch queue tuần tự; chỉ chuyển sự kiện của mục con trực tiếp; so cả đường dẫn firmlink `/System/Volumes/Data/...`; `RootChanged` / không mở được → `overflow` rồi ngừng; `mac:computer` theo dõi `/Volumes` |
| `MacIconProvider` | `NSWorkspace iconForContentType:` / `iconForFile:`, thumbnail `QLThumbnailGenerator` (chờ có huỷ); bitmap BGRA premultiplied đúng `sizePx`. Không có overlay |
| `MacEnvironment` | `~/Library/Application Support/ExplorerPlus` (hoặc `$EXPLORERPLUS_DATA_DIR`), thư mục quen thuộc, volume (`mountedVolumeURLs…`; `usb` = tháo được và không phải ổ trong), Gần đây = Spotlight `kMDItemLastUsedDate` 30 ngày |
| `MacLaneLock` | `flock` trên `$TMPDIR/ExplorerPlus.lanes/lane-<fnv>.lock`; mỗi lần giành là một fd riêng nên hai cửa sổ trong cùng tiến trình cũng loại trừ nhau |
| `MacSpotlight`, `MacTags` | `MDQuery` đồng bộ; tag Finder qua xattr `com.apple.metadata:_kMDItemUserTags` |

**UI** (AppKit, không dùng nib). Một tiến trình, nhiều cửa sổ; mỗi cửa sổ có `AppController` riêng như bản Windows, nên `MacLaneLock` vẫn cần.

| File | Vai trò |
|---|---|
| `main.mm`, `AppDelegate` | Menu chính, Dock menu (= jump list), `application:openURLs:`, Services "Open in ExplorerPlus", khôi phục phiên, badge số job trên Dock, hỏi khi thoát lúc còn thao tác |
| `AppModel` | Dịch vụ platform dùng chung và dữ liệu mọi cửa sổ: `settings.txt`, `folders.txt`, `workspaces.txt`, `session.txt`, `tags.txt` (đọc lại → sửa → ghi dưới `flock` file `.lock`), sidebar nạp nền; báo thay đổi bằng `kEPModelChangedNotification` |
| `MacAppHost` | `PostToUI` = `dispatch_async(main)`, `RequestRender` gộp; `Detach` bỏ task của cửa sổ đã đóng |
| `WindowController` | Bố cục (`NSSplitView`: sidebar · hai panel · xem trước), toolbar, mọi lệnh menu (responder chain), clipboard (cắt = ghi URL + đánh dấu riêng, so `changeCount`), kéo-thả (`DecideDropEffect`: ⌥ = copy, ⌘ = di chuyển; file hứa hẹn qua `NSFilePromiseReceiver`), job + xung đột (sheet), workspace, tag, Quick Look, lưu phiên, chạy nền khi đóng |
| `PaneController` | Một panel: `EPTabBarView`, hàng điều hướng (`NSPathControl`), banner lỗi, `NSTableView` (Chi tiết) / `NSCollectionView` (ba kiểu lưới), thanh trạng thái. Giữ bản sao `DirectoryView` để số hàng luôn khớp `reloadData`; đồng bộ vùng chọn hai chiều với `TabManager` |
| `SidebarController` | `NSOutlineView` source list; cây volume nạp nền; thả vào Pinned = ghim, thả lên tag = gắn tag |
| `TabBarView`, `FileViews`, `JobsView` | View tự vẽ / tuỳ biến: thanh tab (kéo tab qua pasteboard `com.explorerplus.tab`), ô tên có chấm tag, mục lưới, thanh tiến độ job |
| `IconCache` | Cache icon theo `iconClass` / đường dẫn, thumbnail, tag; nạp nền, báo bằng notification gộp 50 ms |
| `PaneSearchView` | Ô tìm kiếm của panel (§11.4): `NSSearchField` trên hàng điều hướng, `EPFileTableView` kết quả phủ lên danh sách, `NSPopUpButton` lọc loại / độ sâu |
| `SearchWindow`, `SettingsWindow`, `Dialogs`, `ShellOps`, `Format` | Tìm kiếm (Core hoặc Spotlight), Cài đặt (áp dụng ngay), `NSAlert`, Open With / Terminal / nén `ditto` · `zip` / giải nén `ditto` · `bsdtar` / Eject, chuỗi hiển thị |

### 11.4 Ô tìm kiếm của panel

Mỗi panel có ô tìm kiếm ở cuối hàng điều hướng, ngay sau ô địa chỉ. Gõ vào ô thì danh sách thư mục của tab được thay bằng kết quả: tên file / thư mục chứa mọi từ đã gõ, ở thư mục đang mở và các thư mục con. Xoá chữ, Esc, bấm đoạn cuối của ô địa chỉ, hoặc đi sang thư mục khác (kể cả mở một thư mục trong kết quả) thì quay về danh sách thư mục.

- **Core** ([core/PaneSearch.h](../src/core/PaneSearch.h)), dùng chung Windows / macOS: mỗi lần gõ, `Start()` huỷ lần tìm trước và chạy `RunFileSearch` trên một luồng riêng sau 150 ms (gõ liên tục chỉ tìm một lần). Kết quả về UI thread theo lô qua `IAppHost::PostToUI`. Luồng của lần tìm bị thay được join khi nó báo xong; khi đóng cửa sổ, `Shutdown()` join tất cả trong vùng canh giờ của §12. Lọc theo loại (tất cả / thư mục / một đuôi file, đếm sẵn số mục mỗi đuôi) chỉ lọc lại kết quả đã có. Giới hạn 5.000 kết quả.
- **So khớp**: mọi từ của truy vấn phải có trong tên (`QuickMatchScore`), trên khoá do platform tạo: `win32::SearchKey` / `macos::SearchKey`. Khoá = NFD → bỏ dấu phụ tổ hợp U+0300–U+036F, `đ` → `d` → NFC → chữ thường. Bước NFC ghép lại âm tiết tiếng Hàn (NFD tách thành jamo, nếu không ghép thì "하" khớp nửa đầu của "한"). Dấu ゛ ゜ của kana (U+3099, U+309A) không nằm trong khoảng bị bỏ nên "が" vẫn khác "か". Chữ Hán không đổi. macOS không dùng `NSDiacriticInsensitiveSearch` vì nó bỏ cả ゛ ゜.
- **Độ sâu**: mặc định 3 cấp thư mục con; chọn được chỉ thư mục hiện tại, 1, 2, 3, 5, 10 cấp hoặc mọi cấp. Lưu ở `settings.txt` (`searchDepth=`, -1 = mọi cấp), dùng chung mọi cửa sổ. Không bao giờ đi vào liên kết: symlink, junction (`EntryFlag_Symlink`), còn shortcut `.lnk` / alias là file nên chỉ khớp theo tên. macOS không đi vào bundle (`.app`...; `SearchOptions::descendPackages = false`), bundle được tính là file. File ẩn theo nút "File ẩn" của cửa sổ.
- **Truy vấn theo tab**: Windows `MainWindow::paneSearches_` (`TabId` → `PaneSearchState`), macOS `EPPaneSearch::_states`. Mỗi lần tính bố cục / refresh, tab đã đóng hoặc đã đi thư mục khác bị bỏ truy vấn. `PaneSearch` của tab đã đóng được giữ lại tới khi luồng đã huỷ của nó kết thúc, để UI không phải chờ (ổ mạng).
- **Lệnh trên kết quả**: lúc bắt đầu hiện kết quả, vùng chọn của danh sách thư mục bị bỏ. Các lệnh trên "mục đang chọn" lấy kết quả đang chọn: Windows `MainWindow::CommandPaths` (Copy / Cut, Delete, Shift+F5 / F6 sang panel kia, Copy as path, Properties, nút toolbar), macOS `-[EPWindowController selectedPaths:]` (mọi lệnh menu, Quick Look, panel xem trước). Kết quả chọn một mục; đổi tên chưa hỗ trợ trong kết quả. Kéo kết quả ra ngoài / sang panel kia; thả lên một thư mục trong kết quả = thả vào thư mục đó. Windows: panel xem trước không xem được kết quả (Ctrl+Enter mở thư mục chứa rồi xem).
- **Bố cục Windows**: panel xem trước bắt đầu dưới hàng điều hướng; hàng điều hướng của panel sát nó kéo dài tới mép phải cửa sổ, nên ô địa chỉ và ô tìm kiếm không bị panel xem trước đẩy hẹp. Panel hẹp hơn 360 DIP thì không có ô tìm kiếm.
- **Tìm nhanh (Ctrl+F, `QuickSearch`)** từ nay chỉ lọc file / thư mục hay dùng và mục Gần đây của Windows; không duyệt thư mục hiện tại nữa (việc đó là của ô tìm kiếm). Tìm kiếm đầy đủ theo tên + nội dung vẫn là F3 / Ctrl+E.

---

## 12. Khởi động, single-instance và vòng đời

Thứ tự khởi động (Win `wWinMain` / Mac `applicationDidFinishLaunching` + `main`):

1. **Mỗi lần mở là một tiến trình** (Win, từ 2026-11-14 — xem cuối mục). Thiết kế ban đầu là single-instance (named mutex + chuyển đường dẫn qua pipe); trên macOS, LaunchServices tự đảm bảo một instance, đường dẫn đến qua `application:openURLs:`.
2. Tạo các đối tượng platform: `Win32FileSystem`, `Win32Watcher`, `Win32IconProvider`.
3. Tạo `AppHost` (gắn với cửa sổ chính để `PostToUI` hoạt động).
4. Tạo `AppController` và **inject** các port qua constructor:
   ```cpp
   AppController app(fs, watcher, icons, host, settings);
   ```
5. Nạp trạng thái phiên trước (tab, đường dẫn) → điều hướng các tab.
6. Hiện cửa sổ **trước khi** liệt kê xong để thời gian mở app cảm giác tức thì.

Tắt ứng dụng: hỏi nếu còn job → lưu phiên → huỷ JobQueue (chờ thao tác ghi dừng hẳn) → dừng các luồng đọc (tìm kiếm, liệt kê, icon, việc lẻ) dưới watchdog 3 giây, quá hạn thì kết thúc tiến trình (luồng kẹt ở ổ mạng chết không huỷ được) → huỷ cửa sổ. Thứ tự huỷ ngược thứ tự tạo.

Cấu hình người dùng (settings, phiên làm việc) lưu trong `%APPDATA%\ExplorerPlus\` và `~/Library/Application Support/ExplorerPlus/`; đường dẫn do platform cung cấp (`IEnvironment`).

Hiện thực Windows (§11.1): **đã bỏ single-instance** (2026-11-14) — mỗi lần mở app (kể cả Win+E, menu chuột phải) là một tiến trình riêng; kéo-thả giữa các instance đi qua OLE (`CF_HDROP`) như với Explorer. Instance đóng sau cùng ghi đè `session.txt` (chỉ bố cục riêng của cửa sổ); cài đặt và dữ liệu dùng chung nằm ở `settings.txt`, ghi ngay khi đổi và báo các instance khác bằng `ExplorerPlus.SettingsChanged`. Biến môi trường `EXPLORERPLUS_DATA_DIR` thay thư mục dữ liệu (chạy thử bản dev mà không đụng dữ liệu thật); nếu không có biến đó, file `ExplorerPlus.datadir` cạnh exe (bản portable) chỉ ra thư mục dữ liệu — trống = thư mục exe, hoặc dòng đầu là đường dẫn tuyệt đối / tương đối so với exe (`Win32Environment::ResolveDataDirConfig`). Khi đó `MigrateLegacyInstall` không chép dữ liệu bản cũ vào `%APPDATA%`. Workspace nằm ở file riêng `workspaces.txt`, ghi ngay khi đổi và báo bằng `ExplorerPlus.WorkspacesChanged` (§11.2). Kiểu sắp xếp theo từng thư mục nằm ở `folders.txt` (§11.1), cũng đọc-sửa-ghi dưới khoá riêng và dùng chung thông điệp `ExplorerPlus.SettingsChanged`. Tham số dòng lệnh: `--new-window` (không khôi phục tab của phiên), `--rect=l,t,r,b`, `--workspace=<id>`, `--wine-agent`, `--win-e` (Win+E: có cửa sổ thì chuyển "This PC" sang cửa sổ dùng gần nhất như dưới đây, không thì mở cửa sổ như mở app). **Chuyển thư mục sang cửa sổ đang mở** ([WindowHandoff.h](../src/ui/win32/WindowHandoff.h)): khi được mở kèm đường dẫn mà không có `--new-window` / `--workspace` / `--rect`, tiến trình mới tìm cửa sổ `ExplorerPlus.MainWindow` cùng exe, đang hiện, không bị khoá bởi hộp thoại modal; chọn cửa sổ có thuộc tính `ExplorerPlus.LastActive` (GetTickCount64 lúc kích hoạt gần nhất) mới nhất và gửi đường dẫn qua `WM_COPYDATA`. Cửa sổ nhận trả TRUE thì tiến trình mới thoát ngay; không cửa sổ nào nhận (bản cũ, khác mức quyền, treo quá 5 giây) thì mở cửa sổ như trước.

**Đổi tên (0.8.0):** app tên cũ là *Dual File Manager* (`DualNativeFileManager.exe`, `%APPDATA%\DualNativeFileManager`, verb `DualFileManager`, khoá Run `DualFileManager.WinE`). Mỗi lần khởi động, `MigrateLegacyInstall()` ([SettingsDialog.cpp](../src/ui/win32/SettingsDialog.cpp)) chạy trước khi nạp phiên: copy file dữ liệu sang `%APPDATA%\ExplorerPlus` nếu thư mục mới chưa có; thấy verb / verb mặc định / khoá Run cũ thì gỡ chúng, dừng agent Win+E cũ (`DualNativeFileManager.WinEAgent`) và bật lại các tuỳ chọn tương ứng với tên mới. Không còn dấu vết cũ thì không làm gì. Tiền tố target CMake `dnfm_*` / tuỳ chọn `DNFM_*` giữ nguyên (chỉ là tên nội bộ của build). Phiên làm việc hiện là file văn bản `key=value` do UI đọc/ghi (chưa phải JSON, chưa nằm trong Core).

---

## 13. Mục tiêu hiệu năng

"Nhanh ngang File Pilot" cần chuyển thành số đo được. Đề xuất ban đầu (đo trên SSD NVMe, máy tầm trung, build Release):

| Kịch bản | Mục tiêu |
|---|---|
| Khởi động lạnh tới khi cửa sổ hiện | < 150 ms |
| Mở thư mục 1.000 file (cache nóng) tới khi vẽ xong | < 16 ms |
| Mở thư mục 100.000 file tới khi vẽ hàng đầu tiên | < 200 ms |
| Đổi cột sắp xếp, 100.000 file | < 50 ms |
| Cuộn | 60 fps ổn định (120 fps trên màn hình 120Hz) |
| Input → phản hồi trên màn hình | < 1 frame |
| Bộ nhớ khi rảnh, 2 panel × 3 tab | < 60 MB |
| Copy file lớn cùng ổ | ≥ 95% tốc độ copy của Explorer/Finder |

Cần một thư mục benchmark (`bench/`) tạo dữ liệu giả (100k file) và đo các kịch bản trên, chạy trước mỗi lần release.

---

## 14. Kiểm thử

- **Core:** unit test trong [tests/core](../tests/core) với các fake ở [tests/core/fakes](../tests/core/fakes):
  - `FakeFileSystem`: in-memory, giả lập được độ trễ (có kiểm tra huỷ) và lỗi theo thư mục.
  - `FakeWatcher`: test gọi `Fire()` để giả lập sự kiện OS.
  - `QueueAppHost`: `PostToUI` xếp hàng; luồng test đóng vai UI thread và gọi `PumpUntil(...)`. Worker là luồng thật nên test kiểm tra được cả race (kết quả đến muộn, huỷ khi đang chạy).

  Đã có: sắp xếp/lọc; quy tắc chọn mục (`Sel_*`); hàng đợi I/O theo gốc ổ và debounce thích ứng (`Vfs_*`); liên kết (junction/symlink) là mục lá; khoá lane giữa hai JobQueue; điều hướng, lịch sử, lỗi điều hướng, kết quả cũ bị bỏ qua; watcher + giữ selection; thư mục đang mở bị mất; sort đồng bộ/bất đồng bộ; đóng tab; JobQueue (copy cây, xung đột, thử lại, move cùng/khác volume, trash/delete, pause/resume/cancel, lane theo ổ, RunNow, huỷ khi đang chờ người dùng); huỷ khi còn việc đang chạy.
  Bộ test tự viết ([TestHarness.h](../tests/common/TestHarness.h)); có thể chuyển sang Catch2/GoogleTest qua vcpkg khi cần. Chạy riêng một nhóm: `dnfm_core_tests Tabs_`.
- **Platform:** integration test trên thư mục tạm thật: liệt kê file Unicode/đường dẫn dài/symlink, copy có huỷ giữa chừng, watcher bắt được tạo/xoá/đổi tên.
- **UI:** kiểm thử tay theo checklist + benchmark ở §13.
- CI: build `core` + test trên Windows, macOS (và Linux cho nhanh); build đầy đủ trên Windows và macOS.

---

## 15. Bảng quyết định kiến trúc

| ID | Quyết định | Lý do | Phương án đã cân nhắc |
|---|---|---|---|
| QĐ-1 | Tách `core`, `platform`, app thành các target CMake riêng | Ép quy tắc phụ thuộc bằng compiler; build Core trên CI | Chỉ dựa vào code review — không đáng tin khi có AI sinh code |
| QĐ-2 | Trạng thái Core chỉ thuộc UI thread; nền tạo dữ liệu bất biến + `PostToUI` | AppKit/D2D đơn luồng; không cần mutex trong logic; dễ suy luận | Core có luồng riêng + mutex — phức tạp, dễ deadlock, vẫn phải marshal sang UI |
| QĐ-3 | UTF-8 `std::string` trong Core | `wstring` khác nhau giữa hai OS | `wstring` (sai trên Mac); `std::u8string` (ít thư viện hỗ trợ, phiền khi in/log); kiểu native theo OS (logic Core phân nhánh) |
| QĐ-4 | Item không giữ handle OS; handle tạo lười trong platform | Không rõ ownership; tạo PIDL cho mọi file rất chậm | `shared_ptr` cho handle mỗi item — chi phí refcount và bộ nhớ cho 100k item |
| QĐ-5 | Một hàng đợi tuần tự cho mỗi ổ vật lý đích | Giữ tinh thần "1-by-1" mà không chặn ổ khác | Một worker toàn cục (chậm khi copy sang nhiều ổ); song song tuỳ ý (HDD bị seek loạn) |
| QĐ-6 | `Result<T>` thay vì exception/`bool` | Lỗi file là chuyện bình thường; cần mã lỗi để ra quyết định | `bool` (mất thông tin); exception (đắt, khó vượt biên Objective-C++) |

---

## 16. Câu hỏi còn mở

1. **Phiên bản OS tối thiểu:** Windows 10 1809+? macOS 13+? Ảnh hưởng tới API dùng được (ví dụ `QLThumbnailGenerator` cần macOS 10.15+).
2. **Ổ mạng / SFTP / archive (zip) như thư mục ảo** có nằm trong phạm vi không? Nếu có, `IFileSystem` cần trở thành nhiều provider đăng ký theo scheme (`file://`, `sftp://`, `zip://`). Ổ mạng, share, thư mục đồng bộ cloud và điện thoại qua Phone Link đã dùng được vì chúng có đường dẫn thật; chúng được tách thành vùng I/O riêng (xem [plans/virtual-locations.md](plans/virtual-locations.md)). Còn mở: provider `shell:` cho nguồn chỉ có trong Shell namespace (MTP qua cáp, FTP).
3. **Tìm kiếm file:** đã có tìm theo tên / nội dung bằng duyệt cây (`core/FileSearch`, cửa sổ `SearchWindow`). Còn mở: dùng chỉ mục của Windows Search / Spotlight cho ổ lớn.
4. **Phím tắt và lệnh:** có cần lớp `Command` trong Core (dùng chung cho menu, phím tắt, command palette) không? Đề xuất: có.
5. **Theme / dark mode** và **đa ngôn ngữ giao diện**: chuỗi giao diện lưu ở đâu, ai dịch.
6. **Telemetry / crash report:** có hay không.
