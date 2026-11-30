// MainWindow: menu chuột phải (gọn / Explorer), menu xem, lịch sử, cột, sidebar; giải nén, ổ đĩa, terminal.

#include "MainWindow.h"

#include <commctrl.h>
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <ctime>
#include <iterator>
#include <cmath>
#include <cwctype>

#include "ConflictDialog.h"
#include "DeviceEject.h"
#include "DragDrop.h"
#include "Format.h"
#include "Archive.h"
#include "DropPolicy.h"
#include "FileNames.h"
#include "JumpList.h"
#include "RecentFilter.h"
#include "Selection.h"
#include "SettingsDialog.h"
#include "ShellIntegration.h"
#include "win32/Win32Util.h"
#include "MainWindowInternal.h"

using namespace mainwindow;

// Chuột phải trên mục trong danh sách: menu gọn hoặc menu Explorer đầy đủ (Cài đặt; Shift → luôn menu đầy đủ).
void MainWindow::ShowItemMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || !tab->view.snapshot) return;
    if (!useCompactMenu_ || KeyDown(VK_SHIFT)) {
        ShowClassicItemMenu(screen);
        return;
    }
    MenuSubject s;
    s.paths = SelectedPaths(*tab);
    if (s.paths.empty()) return;
    const DirectorySnapshot& snap = *tab->view.snapshot;
    std::vector<uint32_t> entries = tab->selection.entries;
    if (entries.empty() && tab->selection.focus) entries.push_back(*tab->selection.focus);
    size_t dirs = 0;
    for (uint32_t e : entries)
        if (e < snap.entries.size() && snap.entries[e].IsDirectory()) ++dirs;
    s.singleDir = s.paths.size() == 1 && dirs == 1;
    s.allFiles = dirs == 0;
    s.drive = IsThisPcTab(*tab);
    if (ShowCompactMenu(s, screen)) ShowClassicItemMenu(screen);
}

void MainWindow::ShowSidebarMenu(size_t index, POINT screen) {
    if (index >= sidebarItems_.size()) return;
    if (sidebarItems_[index].kind == SidebarItem::Kind::Workspace) {
        ShowWorkspaceMenu(sidebarItems_[index].workspaceId, screen);
        return;
    }
    if (!useCompactMenu_ || KeyDown(VK_SHIFT)) {
        ShowClassicSidebarMenu(index, screen);
        return;
    }
    const SidebarItem& item = sidebarItems_[index];
    if (item.path.Empty()) return;
    MenuSubject s;
    s.paths = {item.path};
    s.singleDir = item.directory;
    s.allFiles = !item.directory;
    s.drive = item.kind == SidebarItem::Kind::Drive;
    s.thisPc = item.kind == SidebarItem::Kind::ThisPc;
    s.recent = item.kind == SidebarItem::Kind::Recent;
    s.sidebarIndex = index;
    if (ShowCompactMenu(s, screen)) ShowClassicSidebarMenu(index, screen);
}

// Menu gọn kiểu Windows 11. Lệnh của Shell (Share, Open with, Pin to Quick access, Eject, Properties) chạy qua
// đúng verb trong menu Explorer, nên kết quả giống hệt Explorer.
bool MainWindow::ShowCompactMenu(const MenuSubject& s, POINT screen) {
    enum : UINT {
        kCut = 1, kCopy, kRename, kShare, kDelete,
        kOpen, kNewTab, kOtherPane, kOpenWith, kParent, kPinSidebar, kPinQuick, kJumpList, kCopyPath, kTerminal,
        kCompress, kExtract, kExtractTo, kExtractHere, kEject, kFormat, kRemoveRecent, kProperties, kMore
    };
    const bool inList = !s.sidebarIndex;
    const Path first = s.paths[0];
    const bool pinned = s.singleDir && std::find(pinned_.begin(), pinned_.end(), first) != pinned_.end();
    const bool inQuick = s.singleDir && std::any_of(places_.begin(), places_.end(), [&](const KnownPlace& p) {
                             return SamePathCI(p.path.Str(), first.Str());
                         });
    const DriveInfo* drive = s.drive ? DriveFor(first) : nullptr;
    const bool removable = drive && drive->kind == VolumeKind::Removable;
    const bool usb = drive && drive->usb && s.paths.size() == 1;   // USB flash, ổ cứng / SSD ngoài
    const bool fileItems = !s.drive && !s.thisPc;   // file / thư mục thật (cắt, xoá, chia sẻ được)

    // Hàng icon.
    std::vector<CompactMenuItem> icons;
    if (fileItems) {
        if (inList) icons.push_back({kCut, L"Cut (Ctrl+X)", Glyph::Cut});
        icons.push_back({kCopy, L"Copy (Ctrl+C)", Glyph::Copy});
    }
    if (!s.thisPc && !s.searchResult && s.paths.size() == 1) icons.push_back({kRename, L"Rename (F2)", Glyph::Rename});
    if (fileItems && s.allFiles) icons.push_back({kShare, L"Share", Glyph::Share});
    if (fileItems && inList) icons.push_back({kDelete, L"Delete (Del)", Glyph::Delete});

    // Các lệnh.
    std::vector<CompactMenuItem> items;
    auto add = [&](UINT id, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}, bool sep = false) {
        CompactMenuItem it;
        it.id = id;
        it.text = std::move(text);
        it.glyph = glyph;
        it.shortcut = std::move(shortcut);
        it.separatorBefore = sep;
        items.push_back(std::move(it));
    };
    add(kOpen, L"Open", Glyph::OpenFile, L"Enter");
    items.back().bold = true;
    if (s.singleDir) {
        if (MenuOn(kMenuNewTab)) add(kNewTab, L"Open in new tab", Glyph::NewTab);
        if (MenuOn(kMenuOtherPane)) add(kOtherPane, L"Open in other pane", Glyph::OpenPane);
    }
    if (s.allFiles && s.paths.size() == 1) add(kOpenWith, L"Open with…", Glyph::OpenWith);
    if ((s.recent || s.searchResult) && first.Parent()) add(kParent, L"Open file location", Glyph::FolderOpen, L"Ctrl+Enter");
    // Nhóm lệnh phụ: một vạch ngăn trước mục đầu tiên còn hiện (các mục bật / tắt được trong Cài đặt → Menu).
    bool groupStart = true;
    auto addExtra = [&](UINT id, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}) {
        add(id, std::move(text), glyph, std::move(shortcut), groupStart);
        groupStart = false;
    };
    const bool folder = s.singleDir && !s.thisPc;
    if (folder && MenuOn(kMenuPinQuick))
        addExtra(kPinQuick, inQuick ? L"Unpin from Quick access" : L"Pin to Quick access",
                 inQuick ? Glyph::Unpin : Glyph::Star);
    if (folder && !s.drive && MenuOn(kMenuPinSidebar))
        addExtra(kPinSidebar, pinned ? L"Unpin from sidebar" : L"Pin to sidebar", pinned ? Glyph::Unpin : Glyph::Pin);
    if (folder && MenuOn(kMenuJumpList))
        addExtra(kJumpList, IsJumpShortcut(first) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list",
                 Glyph::JumpList);
    if (!s.thisPc && MenuOn(kMenuCopyPath)) addExtra(kCopyPath, L"Copy as path", Glyph::Link, L"Ctrl+Shift+C");
    if (folder && MenuOn(kMenuTerminal)) addExtra(kTerminal, L"Open in Terminal", Glyph::Terminal);
    else if (fileItems && s.allFiles && s.paths.size() == 1 && first.Parent() && MenuOn(kMenuTerminal))
        addExtra(kTerminal, L"Open Terminal Here", Glyph::Terminal);
    if (fileItems && MenuOn(kMenuCompress)) addExtra(kCompress, L"Compress to ZIP file", Glyph::Zip);
    // Một file nén: "Extract" với menu con (thư mục con theo tên file / ngay tại đây).
    if (fileItems && s.allFiles && s.paths.size() == 1 && IsArchiveName(first.FileName()) && MenuOn(kMenuExtract)) {
        addExtra(kExtract, L"Extract", Glyph::Extract);
        items.back().submenu = {{kExtractTo, ExtractToLabel(first), Glyph::NewFolder},
                                {kExtractHere, L"Extract here", Glyph::FolderOpen}};
    }
    if (removable || usb) addExtra(kEject, L"Eject", nullptr);
    if (usb) addExtra(kFormat, L"Format…", nullptr);
    if (s.recent) addExtra(kRemoveRecent, L"Remove from Recent", Glyph::Cancel);
    add(kProperties, L"Properties", Glyph::Info, L"Alt+Enter", true);
    add(kMore, L"Show more options", Glyph::More, L"Shift+F10", true);

    edit_.Cancel();
    const UINT cmd = contextMenu_.Show(hwnd_, screen, icons, items, theme_, dpi_, kMore);
    auto shellVerb = [&](const wchar_t* verb, const wchar_t* what) {
        if (!InvokeShellVerb(hwnd_, s.paths, verb))
            ShowError(std::wstring(what) + L" isn't available here", L"Use \"Show more options\" for the full Windows menu.");
    };
    switch (cmd) {
    case kCut: ClipboardCopy(true); break;
    case kCopy:
        if (inList) ClipboardCopy(false);
        else SetClipboardFiles(hwnd_, s.paths, false);
        break;
    case kRename:
        if (inList) BeginRename();
        else BeginRenameSidebar(*s.sidebarIndex);
        break;
    case kShare: shellVerb(L"Windows.ModernShare", L"Sharing"); break;
    case kDelete: DeleteSelected(KeyDown(VK_SHIFT)); break;
    case kOpen:
        if (s.singleDir || s.thisPc) {
            NavigateActive(first);
        } else if (s.searchResult) {
            OpenWithShell(first);
        } else if (s.recent || !inList) {
            const Path file = first;
            HWND owner = hwnd_;
            runner_->Post(fs_.IoDomain(file), [file, owner] {
                ShellExecuteW(owner, nullptr, win32::ToShellPath(file).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            });
        } else {
            // Nhiều mục: file mở bằng ứng dụng mặc định, thư mục mở thành tab mới (tối đa 15 mục, như Explorer hỏi).
            // Loại mục lấy từ snapshot đang hiển thị — không hỏi đĩa trên UI thread (ổ mạng có thể treo).
            const TabState* tab = ActiveTab();
            if (!tab || !tab->view.snapshot) break;
            std::vector<uint32_t> ids = tab->selection.entries;   // như SelectedPaths: không chọn gì → mục focus
            if (ids.empty() && tab->selection.focus) ids.push_back(*tab->selection.focus);
            size_t opened = 0;
            for (uint32_t entry : ids) {
                if (entry >= tab->view.snapshot->entries.size()) continue;
                if (++opened > 15) break;
                const Path p = EntryPath(*tab, entry);
                if (tab->view.snapshot->entries[entry].IsDirectory()) {
                    OpenTab(ActiveSide(), p, false);
                    continue;
                }
                HWND owner = hwnd_;
                runner_->Post(fs_.IoDomain(p), [p, owner] {
                    ShellExecuteW(owner, nullptr, win32::ToShellPath(p).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                });
            }
        }
        break;
    case kNewTab: OpenTab(ActiveSide(), first, true); break;
    case kOtherPane: {
        if (!dualPane_) ToggleDualPane();
        if (const TabState* t = ActiveTab(Other(ActiveSide()))) tabs_->Navigate(t->id, first);
        break;
    }
    case kOpenWith:
        if (!ShowOpenWithDialog(hwnd_, first)) shellVerb(L"openas", L"\"Open with\"");
        break;
    case kParent:
        NavigateActive(*first.Parent());
        if (const TabState* t = ActiveTab()) ExpectSelection(t->id, Utf8(first.FileName()), *first.Parent());
        break;
    case kPinSidebar: pinned ? UnpinFolder(first) : PinFolder(first); break;
    case kJumpList: ToggleJumpShortcut(first); break;
    case kPinQuick:
        shellVerb(inQuick ? L"unpinfromhome" : L"pintohome", inQuick ? L"Unpinning" : L"Pinning to Quick access");
        ReloadPlaces();
        break;
    case kCopyPath: {
        std::wstring text;
        for (const Path& p : s.paths) text += (text.empty() ? L"\"" : L"\r\n\"") + DisplayPath(p) + L"\"";
        SetClipboardText(hwnd_, text);
        break;
    }
    case kTerminal:
        if (s.allFiles && first.Parent()) OpenInTerminal(*first.Parent());
        else OpenInTerminal(first);
        break;
    case kCompress:
        if (!CompressToZip(hwnd_, s.paths))
            ShowError(L"Couldn't create the ZIP file", L"Windows' built-in ZIP support isn't available here.");
        break;
    case kExtractTo: ExtractArchiveTo(first, true); break;
    case kExtractHere: ExtractArchiveTo(first, false); break;
    case kEject:
        if (usb) {
            EjectDrive(first);
        } else {   // ổ CD, thẻ nhớ trong đầu đọc gắn sẵn: verb của Explorer (đẩy khay / tháo đĩa)
            shellVerb(L"eject", L"Eject");
            ReloadPlaces();
        }
        break;
    case kFormat: FormatDrive(first); break;
    case kRemoveRecent: HideRecent(first); break;
    case kProperties:
        if (s.paths.size() == 1) ShowShellProperties(hwnd_, first);
        else shellVerb(L"properties", L"Properties");
        break;
    case kMore: return true;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return false;
}

// Nhãn lệnh giải nén vào thư mục con, như Explorer: Extract to "photos\".
std::wstring MainWindow::ExtractToLabel(const Path& archive) const {
    return L"Extract to \"" + win32::Widen(ArchiveStem(archive.FileName())) + L"\\\"";
}

// Mục "Extract" (có menu con) cho menu Explorer đầy đủ và menu sidebar.
AppMenuItem MainWindow::ArchiveMenuItem(UINT toFolderId, UINT hereId, const Path& archive) const {
    AppMenuItem extract;
    extract.text = L"Extract";
    extract.submenu = {{toFolderId, MenuText(ExtractToLabel(archive))}, {hereId, L"Extract here"}};
    return extract;
}

// Giải nén bằng Shell trên luồng nền (hộp thoại tiến độ / trùng tên của Windows).
// subfolder: thư mục con cạnh file nén, tên = tên file bỏ đuôi; ngược lại: ngay thư mục đang chứa file nén.
void MainWindow::ExtractArchiveTo(const Path& archive, bool subfolder) {
    const std::optional<Path> parent = archive.Parent();
    if (!parent || !shellOps_) return;
    Path dest = *parent;
    if (subfolder) {
        const Utf8 name(ArchiveStem(archive.FileName()));
        dest = parent->Join(name);
        // Thư mục mới được tạo ngay, trước khi copy: chọn nó khi nó hiện ra trong danh sách.
        if (const TabState* tab = ActiveTab()) ExpectSelection(tab->id, name, *parent);
    }
    shellOps_->StartExtract(archive, dest);
    UpdateShutdownBlock();
}

// Mọi tab (hai panel) đang ở trong ổ `root` chuyển về This PC, chọn sẵn ổ đó: watcher bỏ handle thư mục
// trên ổ, nên Windows gỡ / format được ổ mà không báo "đang được dùng" vì chính app.
void MainWindow::LeaveDrive(const Path& root) {
    if (!tabs_ || root.Str().size() < 2 || root.Str()[1] != ':') return;
    const std::string drive = root.Str().substr(0, 2);   // "E:"
    std::vector<TabId> inside;
    for (int s = 0; s < 2; ++s)
        for (const auto& t : tabs_->State().Pane(static_cast<PaneSide>(s)).tabs)
            if (t.currentPath.Str().size() >= 2 && SamePathCI(t.currentPath.Str().substr(0, 2), drive))
                inside.push_back(t.id);
    for (TabId id : inside) {
        tabs_->Navigate(id, win32::ThisPcPath());
        ExpectSelection(id, drive, win32::ThisPcPath());
    }
}

// Gỡ an toàn thiết bị USB của ổ trên luồng nền (có thể mất vài giây); lỗi báo bằng hộp thoại của app.
void MainWindow::EjectDrive(const Path& root) {
    const DriveInfo* d = DriveFor(root);
    if (!d || root.Str().empty()) return;
    const std::wstring name = win32::Widen(d->displayName);
    const wchar_t letter = static_cast<wchar_t>(root.Str()[0]);
    LeaveDrive(root);
    runner_->Post([this, letter, name] {
        std::wstring error;
        const bool ok = EjectUsbDrive(letter, error);
        host_.PostToUI([this, ok, name, error] {
            if (!ok) ShowError(L"Couldn't eject " + name, error);
            ReloadPlaces();
        });
    });
}

// Hộp thoại Format của Windows (verb "format" trong menu Explorer của ổ): giống hệt Explorer, kể cả việc
// tự xin quyền quản trị với ổ cứng USB.
void MainWindow::FormatDrive(const Path& root) {
    LeaveDrive(root);
    if (!InvokeShellVerb(hwnd_, {root}, L"format"))
        ShowError(L"Format isn't available here", L"Use \"Show more options\" for the full Windows menu.");
    ReloadPlaces();
}

// Windows Terminal nếu có, ngược lại PowerShell — mở tại thư mục `dir`.
void MainWindow::OpenInTerminal(const Path& dir) {
    const std::wstring path = win32::ToShellPath(dir);
    HWND owner = hwnd_;
    runner_->Post([path, owner] {
        const std::wstring args = L"-d \"" + (path.size() > 3 && path.back() == L'\\' ? path.substr(0, path.size() - 1) : path) + L"\"";
        const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(owner, nullptr, L"wt.exe", args.c_str(), nullptr, SW_SHOWNORMAL));
        if (r <= 32) ShellExecuteW(owner, nullptr, L"powershell.exe", nullptr, path.c_str(), SW_SHOWNORMAL);
    });
}

void MainWindow::ShowClassicItemMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || !tab->view.snapshot) return;
    const auto paths = SelectedPaths(*tab);
    if (paths.empty()) return;
    // Một thư mục (hoặc ổ đĩa trong This PC), hay một file: thêm lệnh của app lên đầu menu Explorer.
    bool singleDir = false, singleFile = false;
    if (paths.size() == 1) {
        const auto& sel = tab->selection.entries;
        const std::optional<uint32_t> entry = sel.size() == 1 ? std::optional<uint32_t>(sel[0]) : tab->selection.focus;
        if (entry && *entry < tab->view.snapshot->entries.size()) {
            singleDir = tab->view.snapshot->entries[*entry].IsDirectory();
            singleFile = !singleDir;
        }
    }
    enum : UINT { kNewTab = kAppMenuFirst, kOtherPane, kPin, kJump, kTerminal, kExtractTo, kExtractHere };
    std::vector<AppMenuItem> top;
    const bool pinned = singleDir && std::find(pinned_.begin(), pinned_.end(), paths[0]) != pinned_.end();
    if (singleDir) {
        if (MenuOn(kMenuNewTab)) top.push_back({kNewTab, L"Open in new tab"});
        if (MenuOn(kMenuOtherPane)) top.push_back({kOtherPane, L"Open in other pane"});
        if (!IsThisPcTab(*tab) && MenuOn(kMenuPinSidebar))
            top.push_back({kPin, pinned ? L"Unpin from sidebar" : L"Pin to sidebar"});
        if (MenuOn(kMenuJumpList))
            top.push_back({kJump, IsJumpShortcut(paths[0]) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list"});
        if (MenuOn(kMenuTerminal)) top.push_back({kTerminal, L"Open in Terminal"});
    } else if (singleFile && paths[0].Parent() && MenuOn(kMenuTerminal)) {
        top.push_back({kTerminal, L"Open Terminal Here"});
    }
    if (singleFile && IsArchiveName(paths[0].FileName()) && MenuOn(kMenuExtract))
        top.push_back(ArchiveMenuItem(kExtractTo, kExtractHere, paths[0]));
    const Path first = paths[0];
    const UINT cmd = ShowShellContextMenu(hwnd_, paths, screen, KeyDown(VK_SHIFT), [&](const std::wstring& verb) {
        if (_wcsicmp(verb.c_str(), L"rename") == 0) {
            BeginRename();
            return true;
        }
        // "Open" / "Open with ExplorerPlus" của một thư mục: mở ngay trong app.
        if (singleDir && (_wcsicmp(verb.c_str(), L"open") == 0 || _wcsicmp(verb.c_str(), L"ExplorerPlus") == 0)) {
            NavigateActive(first);
            return true;
        }
        return false;
    }, top);
    switch (cmd) {
    case kNewTab: OpenTab(ActiveSide(), first, true); break;
    case kOtherPane: {
        if (!dualPane_) ToggleDualPane();
        if (const TabState* t = ActiveTab(Other(ActiveSide()))) tabs_->Navigate(t->id, first);
        break;
    }
    case kPin: pinned ? UnpinFolder(first) : PinFolder(first); break;
    case kJump: ToggleJumpShortcut(first); break;
    case kTerminal:
        if (singleFile && first.Parent()) OpenInTerminal(*first.Parent());
        else OpenInTerminal(first);
        break;
    case kExtractTo: ExtractArchiveTo(first, true); break;
    case kExtractHere: ExtractArchiveTo(first, false); break;
    default: break;
    }
    ReloadPlaces();   // lệnh Shell có thể đã ghim / bỏ ghim Quick access, đổi nhãn ổ...
}

// Chuột phải vào vùng trống: cùng kiểu menu với menu của mục (Cài đặt → Menu; Shift → luôn menu cổ điển).
void MainWindow::ShowBackgroundMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || tab->currentPath.Empty()) return;
    if (!useCompactMenu_ || KeyDown(VK_SHIFT)) {
        ShowClassicBackgroundMenu(screen);
        return;
    }
    if (ShowCompactBackgroundMenu(screen)) ShowClassicBackgroundMenu(screen);
}

// Menu gọn cho vùng trống. Trả true nếu người dùng chọn "Show more options" (chỉ có ở This PC: menu của Windows).
bool MainWindow::ShowCompactBackgroundMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab) return false;
    const TabId id = tab->id;
    const bool thisPc = IsThisPcTab(*tab);
    const Path dir = tab->currentPath;
    enum : UINT {
        kNewFolder = 1, kPaste, kRefresh, kPin, kJump, kCopyPath, kTerminal, kHidden, kDual, kExplorer, kProperties,
        kView, kMore, kViewBase = 100
    };
    const bool pinned = !thisPc && std::find(pinned_.begin(), pinned_.end(), dir) != pinned_.end();
    const bool canPaste = IsClipboardFormatAvailable(CF_HDROP) != 0;

    std::vector<CompactMenuItem> icons;
    if (!thisPc) {
        icons.push_back({kNewFolder, L"New folder (F7)", Glyph::NewFolder});
        CompactMenuItem paste{kPaste, L"Paste (Ctrl+V)", Glyph::Paste};
        paste.enabled = canPaste;
        icons.push_back(std::move(paste));
    }
    icons.push_back({kRefresh, L"Refresh (F5)", Glyph::Refresh});

    std::vector<CompactMenuItem> items;
    auto add = [&](UINT cmdId, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}, bool sep = false,
                   bool checked = false) {
        CompactMenuItem it;
        it.id = cmdId;
        it.text = std::move(text);
        it.glyph = glyph;
        it.shortcut = std::move(shortcut);
        it.separatorBefore = sep;
        it.checked = checked;
        items.push_back(std::move(it));
    };
    add(kView, L"View", Glyph::View);
    {
        const wchar_t* names[4] = {L"Details", L"List", L"Small icons", L"Large icons"};
        const wchar_t* glyphs[4] = {Glyph::ViewDetails, Glyph::ViewList, Glyph::ViewSmallIcons, Glyph::ViewLargeIcons};
        const wchar_t* keys[4] = {L"Ctrl+Shift+4", L"Ctrl+Shift+3", L"Ctrl+Shift+2", L"Ctrl+Shift+1"};
        for (UINT i = 0; i < 4; ++i) {
            CompactMenuItem v{kViewBase + i, names[i], glyphs[i], keys[i]};
            v.checked = v.bold = static_cast<int>(viewMode_) == static_cast<int>(i);
            items.back().submenu.push_back(std::move(v));
        }
    }
    bool groupStart = true;
    auto addExtra = [&](UINT cmdId, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}) {
        add(cmdId, std::move(text), glyph, std::move(shortcut), groupStart);
        groupStart = false;
    };
    if (!thisPc) {
        if (MenuOn(kMenuPinSidebar))
            addExtra(kPin, pinned ? L"Unpin from sidebar" : L"Pin to sidebar", pinned ? Glyph::Unpin : Glyph::Pin);
        if (MenuOn(kMenuJumpList))
            addExtra(kJump, IsJumpShortcut(dir) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list",
                     Glyph::JumpList);
        if (MenuOn(kMenuCopyPath)) addExtra(kCopyPath, L"Copy address", Glyph::Link);
        if (MenuOn(kMenuTerminal)) addExtra(kTerminal, L"Open in Terminal", Glyph::Terminal);
    }
    add(kHidden, L"Show hidden files", Glyph::Hidden, L"Ctrl+H", true, showHidden_);
    add(kDual, L"Two panes", Glyph::OpenPane, L"Ctrl+\\", false, dualPane_);
    if (!thisPc) add(kExplorer, L"Open in Explorer", Glyph::FolderOpen);
    add(kProperties, L"Properties", Glyph::Info, {}, true);
    if (thisPc) add(kMore, L"Show more options", Glyph::More, L"Shift+F10", true);

    edit_.Cancel();
    const UINT cmd = contextMenu_.Show(hwnd_, screen, icons, items, theme_, dpi_, thisPc ? UINT(kMore) : 0u);
    if (cmd >= kViewBase && cmd < kViewBase + 4) {
        SetViewMode(static_cast<ViewMode>(cmd - kViewBase));
        return false;
    }
    switch (cmd) {
    case kNewFolder: BeginNewFolder(); break;
    case kPaste: ClipboardPaste(); break;
    case kRefresh: tabs_->Refresh(id); break;
    case kPin: pinned ? UnpinFolder(dir) : PinFolder(dir); break;
    case kJump: ToggleJumpShortcut(dir); break;
    case kCopyPath: SetClipboardText(hwnd_, DisplayPath(dir)); break;
    case kTerminal: OpenInTerminal(dir); break;
    case kHidden: ToggleHidden(); break;
    case kDual: ToggleDualPane(); break;
    case kExplorer: OpenInExplorer(*runner_, fs_.IoDomain(dir), dir, false); break;
    case kProperties:
        if (thisPc) {
            if (!InvokeShellVerb(hwnd_, {win32::ThisPcPath()}, L"properties"))
                ShowError(L"Properties isn't available here", L"Use \"Show more options\" for the full Windows menu.");
        } else {
            ShowShellProperties(hwnd_, dir);
        }
        break;
    case kMore: return true;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return false;
}

void MainWindow::ShowClassicBackgroundMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || tab->currentPath.Empty()) return;
    if (IsThisPcTab(*tab)) {
        // Nền của This PC: menu Explorer của This PC (Manage, Map network drive, Properties...).
        enum : UINT { kRefresh = kAppMenuFirst, kDual };
        const std::vector<AppMenuItem> top = {{kRefresh, L"Refresh\tF5"},
                                              {kDual, L"Two panes\tCtrl+\\", dualPane_ ? UINT(MF_CHECKED) : 0u}};
        const TabId id = tab->id;
        const UINT cmd = ShowShellContextMenu(hwnd_, {win32::ThisPcPath()}, screen, KeyDown(VK_SHIFT),
                                              [](const std::wstring& verb) {
                                                  return _wcsicmp(verb.c_str(), L"open") == 0;   // đang ở đây rồi
                                              },
                                              top);
        if (cmd == kRefresh) tabs_->Refresh(id);
        else if (cmd == kDual) ToggleDualPane();
        ReloadPlaces();
        return;
    }
    enum : UINT {
        kNewFolder = 1, kPaste, kRefresh, kPin, kJump, kCopyPath, kTerminal, kHidden, kDual, kExplorer, kProperties,
        kViewBase = 100
    };
    const bool pinned = std::find(pinned_.begin(), pinned_.end(), tab->currentPath) != pinned_.end();
    HMENU view = CreatePopupMenu();
    const wchar_t* viewNames[4] = {L"Details", L"List", L"Small icons", L"Large icons"};
    for (UINT i = 0; i < 4; ++i)
        AppendMenuW(view, MF_STRING | (static_cast<int>(viewMode_) == static_cast<int>(i) ? MF_CHECKED : 0), kViewBase + i,
                    viewNames[i]);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"View");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kNewFolder, L"New folder\tF7");
    AppendMenuW(menu, MF_STRING | (IsClipboardFormatAvailable(CF_HDROP) ? 0 : MF_GRAYED), kPaste, L"Paste\tCtrl+V");
    AppendMenuW(menu, MF_STRING, kRefresh, L"Refresh\tF5");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (MenuOn(kMenuPinSidebar)) AppendMenuW(menu, MF_STRING, kPin, pinned ? L"Unpin from sidebar" : L"Pin to sidebar");
    if (MenuOn(kMenuJumpList))
        AppendMenuW(menu, MF_STRING, kJump,
                    IsJumpShortcut(tab->currentPath) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list");
    if (MenuOn(kMenuCopyPath)) AppendMenuW(menu, MF_STRING, kCopyPath, L"Copy address");
    if (MenuOn(kMenuTerminal)) AppendMenuW(menu, MF_STRING, kTerminal, L"Open in Terminal");
    AppendMenuW(menu, MF_STRING | (showHidden_ ? MF_CHECKED : 0), kHidden, L"Show hidden files\tCtrl+H");
    AppendMenuW(menu, MF_STRING | (dualPane_ ? MF_CHECKED : 0), kDual, L"Two panes\tCtrl+\\");
    AppendMenuW(menu, MF_STRING, kExplorer, L"Open in Explorer");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kProperties, L"Properties");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);   // huỷ cả submenu
    const Path dir = tab->currentPath;
    if (cmd >= kViewBase && cmd < kViewBase + 4) {
        SetViewMode(static_cast<ViewMode>(cmd - kViewBase));
        return;
    }
    switch (cmd) {
    case kNewFolder: BeginNewFolder(); break;
    case kPaste: ClipboardPaste(); break;
    case kRefresh: tabs_->Refresh(tab->id); break;
    case kPin: pinned ? UnpinFolder(dir) : PinFolder(dir); break;
    case kJump: ToggleJumpShortcut(dir); break;
    case kCopyPath: SetClipboardText(hwnd_, DisplayPath(dir)); break;
    case kTerminal: OpenInTerminal(dir); break;
    case kHidden: ToggleHidden(); break;
    case kDual: ToggleDualPane(); break;
    case kExplorer: OpenInExplorer(*runner_, fs_.IoDomain(dir), dir, false); break;
    case kProperties: ShowShellProperties(hwnd_, dir); break;
    default: break;
    }
}

void MainWindow::ShowViewMenu(POINT screen) {
    const wchar_t* names[4] = {L"Details\tCtrl+Shift+4", L"List\tCtrl+Shift+3", L"Small icons\tCtrl+Shift+2",
                               L"Large icons\tCtrl+Shift+1"};
    HMENU menu = CreatePopupMenu();
    for (UINT i = 0; i < 4; ++i) {
        MENUITEMINFOW mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING;
        mi.fType = MFT_RADIOCHECK;
        mi.fState = static_cast<int>(viewMode_) == static_cast<int>(i) ? MFS_CHECKED : 0;
        mi.wID = i + 1;
        mi.dwTypeData = const_cast<wchar_t*>(names[i]);
        InsertMenuItemW(menu, i, TRUE, &mi);
    }
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= 4) SetViewMode(static_cast<ViewMode>(cmd - 1));
}

void MainWindow::ShowHistoryMenu(PaneSide side, bool back, POINT screen) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return;
    const auto& stack = back ? tab->backStack : tab->forwardStack;
    if (stack.empty()) return;
    HMENU menu = CreatePopupMenu();
    // Mục gần nhất ở trên cùng (giống trình duyệt / Explorer).
    const size_t count = std::min<size_t>(stack.size(), 20);
    for (size_t i = 1; i <= count; ++i) {
        const Path& p = stack[stack.size() - i];
        // Chỉ tên thư mục / tên ổ đĩa. Lệnh trả về số bước nhảy nên tên trùng không gây nhầm.
        const std::wstring label = MenuText(FolderLabel(p));
        AppendMenuW(menu, MF_STRING, static_cast<UINT>(i), label.c_str());
    }
    ActivatePane(side);
    const UINT steps = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (steps == 0) return;
    if (back) tabs_->GoBack(tab->id, steps);
    else tabs_->GoForward(tab->id, steps);
}

// Chuột phải header cột (giống Explorer): bật/tắt cột, đổi thứ tự, chỉnh độ rộng.
void MainWindow::ShowHeaderMenu(PaneSide side, std::optional<int> column, POINT screen) {
    (void)side;
    enum : UINT { kColBase = 1, kLeft = 20, kRight, kFit, kFitAll, kReset, kSettings };
    const wchar_t* names[kColumnCount] = {L"Name", L"Type", L"Size", L"Date modified"};
    auto pos = [&](int c) { return std::find(columns_.begin(), columns_.end(), c) - columns_.begin(); };
    HMENU menu = CreatePopupMenu();
    for (int c = 0; c < kColumnCount; ++c) {
        const bool shown = static_cast<size_t>(pos(c)) < columns_.size();
        AppendMenuW(menu, MF_STRING | (shown ? MF_CHECKED : 0) | (c == kColName ? MF_GRAYED : 0), kColBase + static_cast<UINT>(c), names[c]);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (column && *column != kColName) {
        const auto p = pos(*column);
        AppendMenuW(menu, MF_STRING | (p <= 1 ? MF_GRAYED : 0), kLeft, L"Move column left");
        AppendMenuW(menu, MF_STRING | (static_cast<size_t>(p) + 1 >= columns_.size() ? MF_GRAYED : 0), kRight,
                    L"Move column right");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    if (column) AppendMenuW(menu, MF_STRING, kFit, L"Size column to fit");
    AppendMenuW(menu, MF_STRING, kFitAll, L"Size all columns to fit");
    AppendMenuW(menu, MF_STRING, kReset, L"Reset columns");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kSettings, L"Settings…");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd >= kColBase && cmd < kColBase + static_cast<UINT>(kColumnCount)) {
        const int c = static_cast<int>(cmd - kColBase);
        SetColumnVisible(c, static_cast<size_t>(pos(c)) >= columns_.size());
    } else if ((cmd == kLeft || cmd == kRight) && column) {
        const auto p = pos(*column);
        const auto q = cmd == kLeft ? p - 1 : p + 1;
        if (q >= 1 && static_cast<size_t>(q) < columns_.size()) std::swap(columns_[p], columns_[q]);
    } else if (cmd == kFit && column) {
        AutoFitColumn(*column);
    } else if (cmd == kFitAll) {
        for (int c : std::vector<int>(columns_)) AutoFitColumn(c);
    } else if (cmd == kReset) {
        columns_ = {kColName, kColModified, kColType, kColSize};
        const float defaults[kColumnCount] = {360, 140, 96, 150};
        for (int c = 0; c < kColumnCount; ++c) colWidth_[c] = defaults[c];
    } else if (cmd == kSettings) {
        ShowSettings();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SetColumnVisible(int column, bool visible) {
    if (column <= kColName || column >= kColumnCount) return;   // cột Tên luôn hiện
    const auto it = std::find(columns_.begin(), columns_.end(), column);
    if (visible && it == columns_.end()) columns_.push_back(column);
    else if (!visible && it != columns_.end()) columns_.erase(it);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Sidebar: menu Explorer của mục (Rename, Properties, Eject, Format, Pin to Quick access...) kèm lệnh của app.
void MainWindow::ShowClassicSidebarMenu(size_t index, POINT screen) {
    if (index >= sidebarItems_.size()) return;
    const SidebarItem item = sidebarItems_[index];
    if (item.path.Empty()) return;
    using Kind = SidebarItem::Kind;
    enum : UINT {
        kNewTab = kAppMenuFirst, kOtherPane, kParent, kPin, kUnpin, kRemoveRecent, kJump, kTerminal,
        kExtractTo, kExtractHere
    };
    const bool dir = item.directory;
    const bool pinned = std::find(pinned_.begin(), pinned_.end(), item.path) != pinned_.end();
    std::vector<AppMenuItem> top;
    if (dir) {
        if (MenuOn(kMenuNewTab)) top.push_back({kNewTab, L"Open in new tab"});
        if (MenuOn(kMenuOtherPane)) top.push_back({kOtherPane, L"Open in other pane"});
    }
    if (dir && item.kind != Kind::ThisPc && MenuOn(kMenuJumpList))
        top.push_back({kJump, IsJumpShortcut(item.path) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list"});
    if (dir && item.kind != Kind::ThisPc && MenuOn(kMenuTerminal)) top.push_back({kTerminal, L"Open in Terminal"});
    if (!dir && IsArchiveName(item.path.FileName()) && MenuOn(kMenuExtract))
        top.push_back(ArchiveMenuItem(kExtractTo, kExtractHere, item.path));
    if (item.kind == Kind::Recent && item.path.Parent()) top.push_back({kParent, L"Open containing folder"});
    if (item.kind == Kind::Pinned) top.push_back({kUnpin, L"Unpin from sidebar"});   // mục đã ghim: luôn gỡ được
    else if (dir && item.kind != Kind::ThisPc && item.kind != Kind::Drive && !pinned && MenuOn(kMenuPinSidebar))
        top.push_back({kPin, L"Pin to sidebar"});
    if (item.kind == Kind::Recent) top.push_back({kRemoveRecent, L"Remove from Recent"});

    const UINT cmd = ShowShellContextMenu(hwnd_, {item.path}, screen, KeyDown(VK_SHIFT), [&](const std::wstring& verb) {
        if (_wcsicmp(verb.c_str(), L"rename") == 0) {
            BeginRenameSidebar(index);
            return true;
        }
        if (dir && (_wcsicmp(verb.c_str(), L"open") == 0 || _wcsicmp(verb.c_str(), L"ExplorerPlus") == 0)) {
            NavigateActive(item.path);
            return true;
        }
        return false;
    }, top);
    switch (cmd) {
    case kNewTab: OpenTab(ActiveSide(), item.path, true); break;
    case kOtherPane: {
        if (!dualPane_) ToggleDualPane();
        const PaneSide other = Other(ActiveSide());
        if (const TabState* t = ActiveTab(other)) tabs_->Navigate(t->id, item.path);
        break;
    }
    case kParent:
        NavigateActive(*item.path.Parent());
        if (const TabState* t = ActiveTab()) ExpectSelection(t->id, Utf8(item.path.FileName()), *item.path.Parent());
        break;
    case kPin: PinFolder(item.path); break;
    case kUnpin: UnpinFolder(item.path); break;
    case kRemoveRecent: HideRecent(item.path); break;
    case kJump: ToggleJumpShortcut(item.path); break;
    case kTerminal: OpenInTerminal(item.path); break;
    case kExtractTo: ExtractArchiveTo(item.path, true); break;
    case kExtractHere: ExtractArchiveTo(item.path, false); break;
    default: break;
    }
    ReloadPlaces();   // Shell có thể đã ghim / bỏ ghim Quick access, đổi nhãn ổ, đẩy USB ra...
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Đổi tên một mục sidebar ngay tại dòng của nó: ổ đĩa → nhãn ổ; thư mục → tên thư mục.
void MainWindow::BeginRenameSidebar(size_t index) {
    if (index >= sidebarItems_.size()) return;
    const SidebarItem item = sidebarItems_[index];
    if (item.kind == SidebarItem::Kind::ThisPc || item.path.Empty()) return;
    ComputeLayout();
    const SidebarRow* row = nullptr;
    for (const auto& r : sidebarRows_)
        if (r.item == index) row = &r;
    if (!row) return;
    std::wstring old;
    D2D1_RECT_F box = D2D1::RectF(SidebarTextLeft(item, row->rect) - 4, row->rect.top + 3, row->rect.right - 4,
                                  row->rect.bottom - 3);
    if (item.kind == SidebarItem::Kind::Drive) {
        old = win32::Widen(item.drive.displayName);
        if (const size_t paren = old.rfind(L" ("); paren != std::wstring::npos) old.resize(paren);
        box.bottom = row->rect.top + 24;
    } else {
        old = win32::Widen(item.path.FileName());
    }
    RenameViaShell(item.path, old, ToPx(box));
}

// Ô sửa tên → IShellFolder::SetNameOf (UAC cho nhãn ổ hệ thống, giống Explorer).
void MainWindow::RenameViaShell(const Path& item, const std::wstring& oldName, const RECT& px) {
    edit_.Show(hwnd_, px, oldName, 0, -1, editFont_, [this, item, oldName](const std::wstring& text) {
        std::wstring name = text;
        while (!name.empty() && name.back() == L' ') name.pop_back();
        if (name == oldName) return;
        const bool drive = item.IsRoot();
        if (!drive) {   // thư mục: cùng quy tắc tên với đổi tên trong danh sách
            std::wstring error;
            name = CleanFileName(name, error);
            if (name.empty()) {
                ShowError(L"Couldn't rename", error);
                return;
            }
        }
        std::wstring error;
        if (!ShellRename(hwnd_, item, name, error)) {
            if (!error.empty()) ShowError(L"Couldn't rename", error);
            return;
        }
        if (!drive) {   // thư mục đã ghim: cập nhật đường dẫn
            if (const auto parent = item.Parent()) {
                const Path renamed = parent->Join(win32::Narrow(name));
                if (std::find(pinned_.begin(), pinned_.end(), item) != pinned_.end())
                    EditShared([&](SharedSettings& s) {
                        for (Path& p : s.pinned)
                            if (p == item) p = renamed;
                    });
            }
        }
        ReloadPlaces();
        if (tabs_)
            for (int s = 0; s < 2; ++s)
                for (const auto& t : tabs_->State().Pane(static_cast<PaneSide>(s)).tabs)
                    if (win32::IsThisPc(t.currentPath)) tabs_->Refresh(t.id);
    });
}

