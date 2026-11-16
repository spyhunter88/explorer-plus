#pragma once
// Workspace: một bộ tab đặt tên (của cả hai panel), mở lại bằng một cú bấm ở sidebar hoặc jump list.
// Xem docs/ARCHITECTURE.md §11.2.
//
// Lưu ở file riêng workspaces.txt trong IEnvironment::UserDataDirectory(), dùng chung cho mọi cửa sổ (mỗi
// cửa sổ là một tiến trình). Mỗi thay đổi ghi file ngay rồi báo các cửa sổ khác đọc lại
// (kWorkspacesChangedMessage), nên không có cửa sổ nào ghi đè thay đổi của cửa sổ khác bằng bản cũ.

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Session.h"


struct Workspace {
    uint64_t                id = 0;          // ổn định (dùng cho --workspace=<id> và jump list)
    Utf8                    name;
    bool                    enabled = true;  // tắt: ẩn khỏi sidebar và jump list, vẫn giữ trong Cài đặt
    std::vector<SessionTab> tabs;            // theo thứ tự; side = panel; active = tab đang mở của panel
};

struct WorkspaceStore {
    std::vector<Workspace> items;   // thứ tự hiển thị
    uint64_t               nextId = 1;

    Workspace*       Find(uint64_t id);
    const Workspace* Find(uint64_t id) const;
    uint64_t         Add(Utf8 name, std::vector<SessionTab> tabs);   // trả id mới
};

WorkspaceStore LoadWorkspaces(const Path& file);
void           SaveWorkspaces(const Path& file, const WorkspaceStore& store);

// Hộp thoại nhập một dòng chữ (tên workspace). nullopt: huỷ hoặc để trống.
std::optional<std::wstring> PromptText(HWND owner, const wchar_t* title, const wchar_t* label,
                                       const std::wstring& initial, const wchar_t* okText);

// Báo mọi cửa sổ của app (trừ `self`) đọc lại workspaces.txt.
extern const UINT kWorkspacesChangedMessage;
void BroadcastWorkspacesChanged(HWND self);
