#pragma once
// Workspace: một bộ tab đặt tên (của cả hai panel), mở lại bằng một cú bấm. Xem docs/ARCHITECTURE.md §11.2.
// Danh sách dùng chung mọi cửa sổ (workspaces.txt). Chỉ có mô hình + parse / serialize; đọc / ghi file và báo
// các cửa sổ khác ở ui/ (ui/win32/Workspaces.h).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "persist/SessionFile.h"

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

WorkspaceStore ParseWorkspaces(std::string_view text);
std::string    SerializeWorkspaces(const WorkspaceStore& store);
