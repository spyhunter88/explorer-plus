#include "persist/WorkspaceStore.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <sstream>

#include "persist/KeyValue.h"

Workspace* WorkspaceStore::Find(uint64_t id) {
    for (Workspace& w : items)
        if (w.id == id) return &w;
    return nullptr;
}

const Workspace* WorkspaceStore::Find(uint64_t id) const {
    for (const Workspace& w : items)
        if (w.id == id) return &w;
    return nullptr;
}

uint64_t WorkspaceStore::Add(Utf8 name, std::vector<SessionTab> tabs) {
    Workspace w;
    w.id = nextId++;
    w.name = std::move(name);
    w.tabs = std::move(tabs);
    items.push_back(std::move(w));
    return items.back().id;
}

// Định dạng (mỗi dòng một khoá):
//   nextId=4
//   workspace=<id>,<bật 0/1>,<tên>     (bắt đầu một workspace; tên có thể chứa dấu phẩy)
//   tab=L,1,C:/Users/me               (tab của workspace ngay trên, giống session.txt)
WorkspaceStore ParseWorkspaces(std::string_view text) {
    WorkspaceStore s;
    size_t current = SIZE_MAX;   // chỉ số (không phải con trỏ: items còn được thêm)
    ForEachKeyValue(text, [&](std::string_view key, const std::string& value) {
        if (key == "nextId") {
            s.nextId = std::max<uint64_t>(s.nextId, std::strtoull(value.c_str(), nullptr, 10));
        } else if (key == "workspace") {
            current = SIZE_MAX;
            const size_t c1 = value.find(',');
            const size_t c2 = c1 == std::string::npos ? std::string::npos : value.find(',', c1 + 1);
            if (c2 == std::string::npos) return;
            Workspace w;
            w.id = std::strtoull(value.substr(0, c1).c_str(), nullptr, 10);
            w.enabled = value.substr(c1 + 1, c2 - c1 - 1) != "0";
            w.name = value.substr(c2 + 1);
            if (w.id == 0 || s.Find(w.id)) return;   // id hỏng / trùng: bỏ cả workspace
            s.nextId = std::max(s.nextId, w.id + 1);
            s.items.push_back(std::move(w));
            current = s.items.size() - 1;
        } else if (key == "tab" && current != SIZE_MAX) {
            if (auto tab = ParseSessionTab(value)) s.items[current].tabs.push_back(std::move(*tab));
        }
    });
    return s;
}

std::string SerializeWorkspaces(const WorkspaceStore& s) {
    std::ostringstream out;
    out << "nextId=" << s.nextId << "\n";
    for (const Workspace& w : s.items) {
        Utf8 name = w.name;
        for (char& c : name)
            if (c == '\r' || c == '\n') c = ' ';
        out << "workspace=" << w.id << "," << (w.enabled ? "1" : "0") << "," << name << "\n";
        for (const SessionTab& t : w.tabs) out << "tab=" << SerializeSessionTab(t) << "\n";
    }
    return out.str();
}
