#include "QuickMatch.h"
#include <algorithm>
#include <vector>
namespace {
bool IsSpace(char c) { return c == ' ' || c == '\t'; }
std::vector<std::string_view> Tokens(std::string_view q) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i < q.size()) {
        while (i < q.size() && IsSpace(q[i])) ++i;
        const size_t start = i;
        while (i < q.size() && !IsSpace(q[i])) ++i;
        if (i > start) out.push_back(q.substr(start, i - start));
    }
    return out;
}
// Ký tự ASCII không phải chữ / số: ranh giới từ ("báo-cáo_2024 (1).pdf"). Byte ≥ 0x80 (UTF-8) coi là chữ.
bool IsSeparator(char c) {
    const auto u = static_cast<unsigned char>(c);
    if (u >= 0x80) return false;
    return !((u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z'));
}
// Điểm của một từ: vị trí khớp tốt nhất trong tên. -1: không có.
int TokenScore(std::string_view name, std::string_view token) {
    int best = -1;
    for (size_t pos = name.find(token); pos != std::string_view::npos; pos = name.find(token, pos + 1)) {
        int s;
        if (pos == 0) s = 300;
        else if (IsSeparator(name[pos - 1])) s = 200;
        else s = 100;
        best = std::max(best, s);
        if (best == 300) break;
    }
    return best;
}
} // namespace
std::optional<int> QuickMatchScore(std::string_view nameKey, std::string_view queryKey) {
    const auto tokens = Tokens(queryKey);
    if (tokens.empty()) return 0;
    int score = 0;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const int s = TokenScore(nameKey, tokens[i]);
        if (s < 0) return std::nullopt;
        score += i == 0 ? s * 2 : s;   // từ đầu tiên quan trọng hơn
    }
    // Trùng nguyên tên, hoặc tên không tính phần mở rộng ("report" ↔ "report.pdf").
    if (tokens.size() == 1) {
        const std::string_view t = tokens[0];
        const size_t dot = nameKey.rfind('.');
        const std::string_view stem = dot == std::string_view::npos || dot == 0 ? nameKey : nameKey.substr(0, dot);
        if (nameKey == t || stem == t) score += 1000;
    }
    // Tên ngắn hơn (phần thừa ít hơn) xếp trước khi các điểm trên bằng nhau.
    score -= static_cast<int>(std::min<size_t>(nameKey.size(), 99) / 3);
    return score;
}
std::string_view LongestQueryToken(std::string_view queryKey) {
    std::string_view best;
    for (std::string_view t : Tokens(queryKey))
        if (t.size() > best.size()) best = t;
    return best;
}
