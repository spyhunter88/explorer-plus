#include "Session.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "win32/Win32Util.h"

// Định dạng (mỗi dòng một khoá):
//   activePane=L
//   showHidden=0
//   dualPane=0
//   sidebar=1
//   pin=D:/Dự án          (lặp lại, mỗi dòng một thư mục)
//   workspaces=1          (bật Workspaces; danh sách workspace nằm ở workspaces.txt — Workspaces.h)
//   jumpList=11           (bitmask nhóm trong jump list của taskbar: kJump* trong SettingsDialog.h)
//   jumpShortcut=D:/a     (lặp lại: danh sách riêng của jump list)
//   previewWidth=300      (DIP)
//   sidebarCollapsed=4    (bitmask: bit 0 Truy cập nhanh, 1 Đã ghim, 2 Gần đây, 3 Máy tính)
//   window=<flags>,<showCmd>,<left>,<top>,<right>,<bottom>
//   tab=L,1,C:/Users/me
Session LoadSession(const Path& file) {
    Session s;
    std::ifstream in(win32::ToNativePath(file));
    if (!in) return s;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "activePane") {
            s.activePane = value == "R" ? PaneSide::Right : PaneSide::Left;
        } else if (key == "showHidden") {
            s.showHidden = value == "1";
        } else if (key == "dualPane") {
            s.dualPane = value == "1";
        } else if (key == "sidebar") {
            s.showSidebar = value != "0";
        } else if (key == "pin" && !value.empty()) {
            s.pinned.emplace_back(value);
        } else if (key == "view") {
            s.viewMode = std::atoi(value.c_str());
        } else if (key == "extensions") {
            s.showExtensions = value != "0";
        } else if (key == "confirmTrash") {
            s.confirmTrash = value != "0";
        } else if (key == "fileDialogs") {
            s.windowsFileDialogs = value == "windows";
        } else if (key == "preview") {
            s.showPreview = value == "1";
        } else if (key == "columns") {
            float a = 0, b = 0, c = 0;
            if (sscanf_s(value.c_str(), "%f,%f,%f", &a, &b, &c) == 3) {
                s.columns[0] = a;
                s.columns[1] = b;
                s.columns[2] = c;
            }
        } else if (key == "colWidths") {
            float w[4] = {};
            if (sscanf_s(value.c_str(), "%f,%f,%f,%f", &w[0], &w[1], &w[2], &w[3]) == 4)
                for (int i = 0; i < 4; ++i) s.columnWidths[i] = w[i];
        } else if (key == "colOrder") {
            std::vector<int> order;
            std::istringstream list(value);
            std::string item;
            while (std::getline(list, item, ','))
                if (!item.empty()) order.push_back(std::atoi(item.c_str()));
            s.columnOrder = std::move(order);
        } else if (key == "recentHide" && !value.empty()) {
            s.recentHidden.emplace_back(value);
        } else if (key == "recentIgnore" && !value.empty()) {
            s.recentIgnorePaths.push_back(value);
        } else if (key == "recentIgnoreTypes") {
            s.recentIgnoreTypes = value;
        } else if (key == "menuStyle") {
            s.compactMenu = value != "classic";
        } else if (key == "workspaces") {
            s.workspacesEnabled = value != "0";
        } else if (key == "workspaceMaxTabs") {
            const int v = std::atoi(value.c_str());
            if (v >= 1) s.workspaceMaxTabs = std::min(v, 50);
        } else if (key == "jumpList" && !value.empty()) {
            s.jumpListSources = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
        } else if (key == "jumpShortcut" && !value.empty()) {
            s.jumpShortcuts.emplace_back(value);
        } else if (key == "recentHideFolders") {   // khoá cũ: "không hiện thư mục" = chỉ file
            if (value == "1") s.recentShow = 1;
        } else if (key == "recentShow") {
            const int v = std::atoi(value.c_str());
            if (v >= 0 && v <= 2) s.recentShow = v;
        } else if (key == "recentCount") {
            const int v = std::atoi(value.c_str());
            if (v >= 1) s.recentCount = std::min(v, 20);
        } else if (key == "previewWidth") {
            s.previewWidth = static_cast<float>(std::atof(value.c_str()));
        } else if (key == "sidebarCollapsed" && !value.empty()) {
            s.sidebarCollapsed = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
        } else if (key == "window") {
            WINDOWPLACEMENT wp{};
            wp.length = sizeof(wp);
            unsigned flags = 0, show = 0;
            long l = 0, t = 0, r = 0, b = 0;
            if (sscanf_s(value.c_str(), "%u,%u,%ld,%ld,%ld,%ld", &flags, &show, &l, &t, &r, &b) == 6 && r > l &&
                b > t) {
                wp.flags = flags;
                wp.showCmd = show;
                wp.rcNormalPosition = RECT{l, t, r, b};
                s.placement = wp;
            }
        } else if (key == "tab" && value.size() > 4 && value[1] == ',' && value[3] == ',') {
            SessionTab tab;
            tab.side = value[0] == 'R' ? PaneSide::Right : PaneSide::Left;
            tab.active = value[2] == '1';
            tab.path = Path(value.substr(4));
            if (!tab.path.Empty()) s.tabs.push_back(std::move(tab));
        }
    }
    return s;
}

void SaveSession(const Path& file, const Session& s) {
    std::ostringstream out;
    out << "activePane=" << (s.activePane == PaneSide::Right ? "R" : "L") << "\n";
    out << "showHidden=" << (s.showHidden ? "1" : "0") << "\n";
    out << "dualPane=" << (s.dualPane ? "1" : "0") << "\n";
    out << "sidebar=" << (s.showSidebar ? "1" : "0") << "\n";
    for (const Path& p : s.pinned) out << "pin=" << p.Str() << "\n";
    out << "view=" << s.viewMode << "\n";
    out << "extensions=" << (s.showExtensions ? "1" : "0") << "\n";
    out << "preview=" << (s.showPreview ? "1" : "0") << "\n";
    out << "confirmTrash=" << (s.confirmTrash ? "1" : "0") << "\n";
    out << "colWidths=" << s.columnWidths[0] << "," << s.columnWidths[1] << "," << s.columnWidths[2] << ","
        << s.columnWidths[3] << "\n";
    if (s.columnOrder) {
        out << "colOrder=";
        for (size_t i = 0; i < s.columnOrder->size(); ++i) out << (i ? "," : "") << (*s.columnOrder)[i];
        out << "\n";
    }
    for (const Path& p : s.recentHidden) out << "recentHide=" << p.Str() << "\n";
    for (const Utf8& p : s.recentIgnorePaths) out << "recentIgnore=" << p << "\n";
    out << "recentIgnoreTypes=" << s.recentIgnoreTypes << "\n";
    out << "recentShow=" << s.recentShow << "\n";
    out << "recentCount=" << s.recentCount << "\n";
    out << "menuStyle=" << (s.compactMenu ? "compact" : "classic") << "\n";
    out << "workspaces=" << (s.workspacesEnabled ? "1" : "0") << "\n";
    out << "workspaceMaxTabs=" << s.workspaceMaxTabs << "\n";
    out << "jumpList=" << s.jumpListSources << "\n";
    for (const Path& p : s.jumpShortcuts) out << "jumpShortcut=" << p.Str() << "\n";
    if (s.previewWidth > 0) out << "previewWidth=" << s.previewWidth << "\n";
    if (s.sidebarCollapsed) out << "sidebarCollapsed=" << *s.sidebarCollapsed << "\n";
    if (s.placement) {
        const RECT& r = s.placement->rcNormalPosition;
        out << "window=" << s.placement->flags << "," << s.placement->showCmd << "," << r.left << "," << r.top << ","
            << r.right << "," << r.bottom << "\n";
    }
    for (const SessionTab& t : s.tabs)
        out << "tab=" << (t.side == PaneSide::Right ? "R" : "L") << "," << (t.active ? "1" : "0") << ","
            << t.path.Str() << "\n";

    // Ghi file tạm rồi thay thế, tránh hỏng file khi đang ghi thì mất điện.
    const std::wstring target = win32::ToNativePath(file);
    const std::wstring temp = target + L".tmp";
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f << out.str();
    }
    MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
}
