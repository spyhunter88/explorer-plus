#pragma once
// Đọc / ghi workspaces.txt, hộp thoại nhập tên, báo các cửa sổ khác. Mô hình (Workspace = bộ tab đặt tên của
// cả hai panel) và định dạng nằm ở Core: persist/WorkspaceStore.h. Xem docs/ARCHITECTURE.md §11.2.
//
// Lưu ở file riêng workspaces.txt trong IEnvironment::UserDataDirectory(), dùng chung cho mọi cửa sổ (mỗi
// cửa sổ là một tiến trình). Mỗi thay đổi ghi file ngay rồi báo các cửa sổ khác đọc lại
// (kWorkspacesChangedMessage), nên không có cửa sổ nào ghi đè thay đổi của cửa sổ khác bằng bản cũ.

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "persist/WorkspaceStore.h"


WorkspaceStore LoadWorkspaces(const Path& file);
void           SaveWorkspaces(const Path& file, const WorkspaceStore& store);

// Hộp thoại nhập một dòng chữ (tên workspace). nullopt: huỷ hoặc để trống.
std::optional<std::wstring> PromptText(HWND owner, const wchar_t* title, const wchar_t* label,
                                       const std::wstring& initial, const wchar_t* okText);

// Báo mọi cửa sổ của app (trừ `self`) đọc lại workspaces.txt.
extern const UINT kWorkspacesChangedMessage;
void BroadcastWorkspacesChanged(HWND self);
