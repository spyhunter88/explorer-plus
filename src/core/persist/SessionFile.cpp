#include "persist/SessionFile.h"

#include <cstdlib>
#include <sstream>

#include "persist/KeyValue.h"

// Định dạng (mỗi dòng một khoá):
//   activePane=L          showHidden=0          dualPane=0          sidebar=1
//   view=0                extensions=1          preview=0
//   colWidths=360,140,96,150                    colOrder=0,3,1,2
//   previewWidth=300      (DIP)
//   sidebarCollapsed=4    (bitmask: bit 0 Truy cập nhanh, 1 Đã ghim, 2 Gần đây, 3 Máy tính, 4 Workspaces)
//   window=<flags>,<showCmd>,<left>,<top>,<right>,<bottom>
//   tab=L,1,C:/Users/me   (panel, tab đang mở của panel, đường dẫn)

std::optional<SessionTab> ParseSessionTab(std::string_view value) {
    if (value.size() <= 4 || value[1] != ',' || value[3] != ',') return std::nullopt;
    SessionTab tab;
    tab.side = value[0] == 'R' ? PaneSide::Right : PaneSide::Left;
    tab.active = value[2] == '1';
    tab.path = Path(Utf8(value.substr(4)));
    if (tab.path.Empty()) return std::nullopt;
    return tab;
}

std::string SerializeSessionTab(const SessionTab& t) {
    return std::string(t.side == PaneSide::Right ? "R" : "L") + "," + (t.active ? "1" : "0") + "," + t.path.Str();
}

Session ParseSession(std::string_view text) {
    Session s;
    ForEachKeyValue(text, [&](std::string_view key, const std::string& value) {
        if (key == "activePane") {
            s.activePane = value == "R" ? PaneSide::Right : PaneSide::Left;
        } else if (key == "showHidden") {
            s.showHidden = value == "1";
        } else if (key == "dualPane") {
            s.dualPane = value == "1";
        } else if (key == "sidebar") {
            s.showSidebar = value != "0";
        } else if (key == "view") {
            s.viewMode = std::atoi(value.c_str());
        } else if (key == "extensions") {
            s.showExtensions = value != "0";
        } else if (key == "preview") {
            s.showPreview = value == "1";
        } else if (key == "columns") {
            const auto v = ParseNumberList(value);
            if (v.size() == 3)
                for (int i = 0; i < 3; ++i) s.columns[i] = static_cast<float>(v[static_cast<size_t>(i)]);
        } else if (key == "colWidths") {
            const auto v = ParseNumberList(value);
            if (v.size() == 4)
                for (int i = 0; i < 4; ++i) s.columnWidths[i] = static_cast<float>(v[static_cast<size_t>(i)]);
        } else if (key == "colOrder") {
            std::vector<int> order;
            for (double d : ParseNumberList(value)) order.push_back(static_cast<int>(d));
            s.columnOrder = std::move(order);
        } else if (key == "previewWidth") {
            s.previewWidth = static_cast<float>(std::atof(value.c_str()));
        } else if (key == "sidebarCollapsed") {
            if (!value.empty()) s.sidebarCollapsed = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
        } else if (key == "window") {
            const auto v = ParseNumberList(value);
            if (v.size() == 6 && v[4] > v[2] && v[5] > v[3]) {
                WindowPlacement wp;
                wp.flags = static_cast<uint32_t>(v[0]);
                wp.showCmd = static_cast<uint32_t>(v[1]);
                wp.left = static_cast<int32_t>(v[2]);
                wp.top = static_cast<int32_t>(v[3]);
                wp.right = static_cast<int32_t>(v[4]);
                wp.bottom = static_cast<int32_t>(v[5]);
                s.placement = wp;
            }
        } else if (key == "tab") {
            if (auto tab = ParseSessionTab(value)) s.tabs.push_back(std::move(*tab));
        } else if (s.legacy.ParseKey(key, value)) {   // session.txt kiểu cũ (≤ 0.8.0)
            s.hasLegacy = true;
        }
    });
    return s;
}

std::string SerializeSession(const Session& s) {
    std::ostringstream out;
    out << "activePane=" << (s.activePane == PaneSide::Right ? "R" : "L") << "\n";
    out << "showHidden=" << (s.showHidden ? "1" : "0") << "\n";
    out << "dualPane=" << (s.dualPane ? "1" : "0") << "\n";
    out << "sidebar=" << (s.showSidebar ? "1" : "0") << "\n";
    out << "view=" << s.viewMode << "\n";
    out << "extensions=" << (s.showExtensions ? "1" : "0") << "\n";
    out << "preview=" << (s.showPreview ? "1" : "0") << "\n";
    out << "colWidths=" << s.columnWidths[0] << "," << s.columnWidths[1] << "," << s.columnWidths[2] << ","
        << s.columnWidths[3] << "\n";
    if (s.columnOrder) {
        out << "colOrder=";
        for (size_t i = 0; i < s.columnOrder->size(); ++i) out << (i ? "," : "") << (*s.columnOrder)[i];
        out << "\n";
    }
    if (s.previewWidth > 0) out << "previewWidth=" << s.previewWidth << "\n";
    if (s.sidebarCollapsed) out << "sidebarCollapsed=" << *s.sidebarCollapsed << "\n";
    if (s.placement) {
        const WindowPlacement& p = *s.placement;
        out << "window=" << p.flags << "," << p.showCmd << "," << p.left << "," << p.top << "," << p.right << ","
            << p.bottom << "\n";
    }
    for (const SessionTab& t : s.tabs) out << "tab=" << SerializeSessionTab(t) << "\n";
    return out.str();
}
