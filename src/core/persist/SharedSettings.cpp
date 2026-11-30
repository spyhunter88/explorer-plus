#include "persist/SharedSettings.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

#include "persist/KeyValue.h"

// Định dạng (mỗi dòng một khoá; khoá lặp lại = danh sách):
//   confirmTrash=1            fileDialogs=app | windows       menuStyle=compact | classic
//   menuItems=4294967295
//   recentIgnore=C:/Temp      recentIgnoreTypes=.tmp; .log    recentShow=0      recentCount=7
//   workspaces=1              workspaceMaxTabs=20
//   jumpList=11               jumpShortcut=D:/a
//   searchDepth=3             (ô tìm kiếm của panel: số cấp thư mục con; -1 = không giới hạn)
//   pin=D:/Dự án              recentHide=C:/x.txt
bool SharedSettings::ParseKey(std::string_view key, const std::string& value) {
    if (key == "confirmTrash") {
        confirmTrash = value != "0";
    } else if (key == "fileDialogs") {
        windowsFileDialogs = value == "windows";
    } else if (key == "menuStyle") {
        compactMenu = value != "classic";
    } else if (key == "menuItems") {
        if (!value.empty()) contextMenuItems = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
    } else if (key == "recentIgnore") {
        if (!value.empty()) recentIgnorePaths.push_back(value);
    } else if (key == "recentIgnoreTypes") {
        recentIgnoreTypes = value;
    } else if (key == "recentHideFolders") {   // khoá cũ: "không hiện thư mục" = chỉ file
        if (value == "1") recentShow = 1;
    } else if (key == "recentShow") {
        const int v = std::atoi(value.c_str());
        if (v >= 0 && v <= 2) recentShow = v;
    } else if (key == "recentCount") {
        const int v = std::atoi(value.c_str());
        if (v >= 1) recentCount = std::min(v, 20);
    } else if (key == "workspaces") {
        workspacesEnabled = value != "0";
    } else if (key == "workspaceMaxTabs") {
        const int v = std::atoi(value.c_str());
        if (v >= 1) workspaceMaxTabs = std::min(v, 50);
    } else if (key == "searchDepth") {
        const int v = std::atoi(value.c_str());
        if (!value.empty()) searchDepth = v < 0 ? -1 : std::min(v, 99);
    } else if (key == "jumpList") {
        if (!value.empty()) jumpListSources = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
    } else if (key == "jumpShortcut") {
        if (!value.empty()) jumpShortcuts.emplace_back(value);
    } else if (key == "pin") {
        if (!value.empty()) pinned.emplace_back(value);
    } else if (key == "recentHide") {
        if (!value.empty()) recentHidden.emplace_back(value);
    } else {
        return false;
    }
    return true;
}

std::string SerializeSharedSettings(const SharedSettings& s) {
    std::ostringstream out;
    out << "confirmTrash=" << (s.confirmTrash ? "1" : "0") << "\n";
    out << "fileDialogs=" << (s.windowsFileDialogs ? "windows" : "app") << "\n";
    out << "menuStyle=" << (s.compactMenu ? "compact" : "classic") << "\n";
    out << "menuItems=" << s.contextMenuItems << "\n";
    for (const Utf8& p : s.recentIgnorePaths) out << "recentIgnore=" << p << "\n";
    out << "recentIgnoreTypes=" << s.recentIgnoreTypes << "\n";
    out << "recentShow=" << s.recentShow << "\n";
    out << "recentCount=" << s.recentCount << "\n";
    out << "workspaces=" << (s.workspacesEnabled ? "1" : "0") << "\n";
    out << "workspaceMaxTabs=" << s.workspaceMaxTabs << "\n";
    out << "searchDepth=" << s.searchDepth << "\n";
    out << "jumpList=" << s.jumpListSources << "\n";
    for (const Path& p : s.jumpShortcuts) out << "jumpShortcut=" << p.Str() << "\n";
    for (const Path& p : s.pinned) out << "pin=" << p.Str() << "\n";
    for (const Path& p : s.recentHidden) out << "recentHide=" << p.Str() << "\n";
    return out.str();
}

SharedSettings ParseSharedSettings(std::string_view text) {
    SharedSettings s;
    ForEachKeyValue(text, [&](std::string_view key, const std::string& value) { s.ParseKey(key, value); });
    return s;
}
