#pragma once
// Định dạng file văn bản `key=value` (mỗi dòng một khoá; khoá lặp lại = danh sách) dùng cho session.txt,
// settings.txt, workspaces.txt. Chỉ xử lý chuỗi — đọc/ghi file do UI / platform làm.

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

// Gọi fn(key, value) cho mỗi dòng có dấu '='; bỏ '\r' cuối dòng, bỏ dòng không có '='.
template <class F>
void ForEachKeyValue(std::string_view text, F&& fn) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        fn(line.substr(0, eq), std::string(line.substr(eq + 1)));
    }
}

// "1,2.5,-3" → {1, 2.5, -3}. Mục rỗng / không phải số bị bỏ qua.
inline std::vector<double> ParseNumberList(std::string_view text, char sep = ',') {
    std::vector<double> out;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find(sep, pos);
        if (end == std::string_view::npos) end = text.size();
        const std::string item(text.substr(pos, end - pos));
        if (!item.empty()) {
            char* stop = nullptr;
            const double v = std::strtod(item.c_str(), &stop);
            if (stop != item.c_str()) out.push_back(v);
        }
        pos = end + 1;
    }
    return out;
}
