#pragma once
// Hằng số và kiểu dùng chung của ui/macos. Header thuần C++.
#include <cstdint>

// Kiểu xem (lưu trong session.txt dưới dạng số, cùng giá trị với bản Windows).
enum class ViewMode : int { Details = 0, List = 1, SmallIcons = 2, LargeIcons = 3 };

// Cột ở chế độ Chi tiết. 0..3 trùng id cột của Windows (session.txt: columnWidths=, columns=);
// kColTags chỉ có trên macOS.
enum Column : int { kColName = 0, kColType, kColSize, kColModified, kColTags, kColumnCount };

// Mục lớn của sidebar; bit (1 << section) trong Session::sidebarCollapsed = đang thu gọn.
// 0..4 trùng bản Windows; mục mới luôn thêm vào cuối.
enum SidebarSection : int {
    kSectionQuick = 0, kSectionPinned, kSectionRecent, kSectionComputer, kSectionWorkspaces, kSectionTags,
    kSectionCount
};

// Lệnh riêng của app trong menu chuột phải (SharedSettings::contextMenuItems), cùng bit với Windows.
// kMenuPinQuick không có trên macOS (Finder không cho app khác sửa mục Favorites); kMenuJumpList = "Dock menu".
inline constexpr uint32_t kMenuNewTab = 1u << 0, kMenuOtherPane = 1u << 1, kMenuPinQuick = 1u << 2,
                          kMenuPinSidebar = 1u << 3, kMenuJumpList = 1u << 4, kMenuCopyPath = 1u << 5,
                          kMenuTerminal = 1u << 6, kMenuCompress = 1u << 7, kMenuExtract = 1u << 8;

// Nhóm của Dock menu (SharedSettings::jumpListSources) — tương đương jump list của taskbar Windows.
inline constexpr uint32_t kJumpPinned = 1, kJumpWorkspaces = 2, kJumpQuickAccess = 4, kJumpShortcuts = 8;

inline constexpr int   kRecentCountMax = 20;
inline constexpr int   kWorkspaceTabsLimit = 50;
inline constexpr float kCutOpacity = 0.45f;   // mục đang bị cắt (clipboard) vẽ mờ
