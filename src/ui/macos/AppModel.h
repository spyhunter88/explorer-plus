#pragma once
// Trạng thái dùng chung cho MỌI cửa sổ của app (macOS: một tiến trình, nhiều cửa sổ).
// Chỉ dùng trên main thread (trừ các dịch vụ platform, vốn an toàn đa luồng).
//
// Dữ liệu người dùng nằm ở IEnvironment::UserDataDirectory() (~/Library/Application Support/ExplorerPlus),
// cùng định dạng file với bản Windows (Core: persist/):
//   settings.txt   — SharedSettings: cài đặt, thư mục ghim, mục Gần đây đã ẩn, "My shortcuts" của Dock menu
//   folders.txt    — FolderPrefs: kiểu sắp xếp riêng từng thư mục
//   workspaces.txt — WorkspaceStore
//   session.txt    — Session của cửa sổ đóng sau cùng
//   tags.txt       — (chỉ macOS) tag Finder do người dùng thêm, kèm màu: "tag=<màu>,<tên>"
// Mỗi thay đổi: đọc lại file → sửa → ghi (flock trên file .lock cạnh nó, phòng khi có tiến trình thứ hai
// chạy bằng `open -n`) → báo các cửa sổ qua NSNotification kEPModelChangedNotification.
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "macos/MacEnvironment.h"
#include "macos/MacFileSystem.h"
#include "macos/MacIconProvider.h"
#include "macos/MacLaneLock.h"
#include "macos/MacTags.h"
#include "macos/MacWatcher.h"
#include "persist/FolderPrefs.h"
#include "persist/SessionFile.h"
#include "persist/SharedSettings.h"
#include "persist/WorkspaceStore.h"

#ifdef __OBJC__
#import <Foundation/Foundation.h>
extern NSNotificationName const kEPModelChangedNotification;   // settings / workspaces / sidebar đổi
#endif

class AppModel {
public:
    static AppModel& Get();

    // Dịch vụ platform dùng chung (an toàn đa luồng).
    MacFileSystem   fs;
    MacWatcher      watcher;
    MacIconProvider icons;
    MacEnvironment  env;
    MacLaneLock     laneLock;

    void Load();   // khi khởi động: đọc settings / folders / workspaces / tags, nạp sidebar

    Path DataDir() const { return dataDir_; }

    // --- settings.txt ---
    const SharedSettings& Shared() const { return shared_; }
    void EditShared(const std::function<void(SharedSettings&)>& edit);

    // --- folders.txt (kiểu sắp xếp theo thư mục) ---
    SortSpec SortForFolder(const Path& dir);                  // TabManagerOptions::sortForFolder
    void     StoreFolderSort(const Path& dir, const SortSpec& sort);
    void     FlushFolderPrefs();                              // ghi số lần mở đang giữ trong bộ nhớ

    // --- workspaces.txt ---
    const WorkspaceStore& Workspaces() const { return workspaces_; }
    void EditWorkspaces(const std::function<void(WorkspaceStore&)>& edit);

    // --- session.txt ---
    Session LoadSession() const;
    void    SaveSession(const Session& s);

    // --- Sidebar: nạp trên luồng nền, xong thì báo kEPModelChangedNotification ---
    const std::vector<KnownPlace>& Places() const { return places_; }
    const std::vector<DriveInfo>&  Drives() const { return drives_; }
    const std::vector<KnownPlace>& Recent() const { return recent_; }   // đã lọc theo Cài đặt
    const DriveInfo* DriveFor(const Path& root) const;               // volume có đúng gốc này
    const DriveInfo* VolumeContaining(const Path& path) const;       // volume chứa đường dẫn (gốc dài nhất)
    void ReloadPlaces();
    void HideRecent(const Path& path);

    // --- Tag (Finder) ---
    const std::vector<macos::FinderTag>& Tags() const { return tags_; }   // 7 tag màu + tag người dùng thêm
    int  ColorForTag(const Utf8& name) const;                             // 0 nếu không biết
    void RememberTag(const macos::FinderTag& tag);                        // tag mới thấy / vừa tạo
    void ForgetTag(const Utf8& name);                                     // bỏ khỏi sidebar (tag chuẩn: không)

    void NotifyChanged();   // gộp nhiều lần gọi trong một vòng lặp sự kiện

private:
    AppModel() = default;
    Path File(const char* name) const { return dataDir_.Join(name); }
    void ApplyRecentFilter();
    void SaveTags();

    Path                           dataDir_;
    SharedSettings                 shared_;
    FolderPrefs                    folderPrefs_;
    std::map<Utf8, std::pair<Path, uint32_t>> folderOpens_;   // số lần mở chưa ghi xuống folders.txt
    WorkspaceStore                 workspaces_;
    std::vector<KnownPlace>        places_;
    std::vector<DriveInfo>         drives_;
    std::vector<KnownPlace>        recentAll_, recent_;
    std::vector<macos::FinderTag>  tags_;
    bool                           loadingPlaces_ = false;
    bool                           notifyPending_ = false;
};
