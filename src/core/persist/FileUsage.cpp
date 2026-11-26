#include "persist/FileUsage.h"
#include <algorithm>
#include <cstdlib>
#include <sstream>
#include "persist/KeyValue.h"
const FileUse* FileUsage::Find(std::string_view key) const {
    for (const FileUse& f : items)
        if (f.key == key) return &f;
    return nullptr;
}
void FileUsage::NoteOpen(const Path& path, Utf8 key, int64_t now, uint32_t times) {
    if (path.Empty() || key.empty() || times == 0) return;
    FileUse* use = nullptr;
    for (FileUse& f : items)
        if (f.key == key) use = &f;
    if (!use) {
        FileUse f;
        f.key = std::move(key);
        items.push_back(std::move(f));
        use = &items.back();
    }
    use->path = path;   // dạng hoa/thường mới nhất
    use->lastUsed = std::max(use->lastUsed, now);
    use->opens = static_cast<uint32_t>(std::min<uint64_t>(0xFFFFFFFFull, static_cast<uint64_t>(use->opens) + times));
}
bool FileUsage::Remove(std::string_view key) {
    const auto n = std::erase_if(items, [&](const FileUse& f) { return f.key == key; });
    return n > 0;
}
void FileUsage::Prune(int64_t now, size_t maxItems) {
    if (items.size() <= maxItems) return;
    const auto ranked = RankByFrecency(*this, now, maxItems);
    std::vector<FileUse> out;
    out.reserve(ranked.size());
    for (const FileUse& f : items)
        if (std::find(ranked.begin(), ranked.end(), &f) != ranked.end()) out.push_back(f);
    items = std::move(out);
}
double FrecencyScore(const FileUse& use, int64_t now) {
    constexpr int64_t kDay = 24 * 60 * 60;
    const int64_t age = std::max<int64_t>(0, now - use.lastUsed);
    double weight;
    if (age < 4 * kDay) weight = 100;
    else if (age < 14 * kDay) weight = 70;
    else if (age < 31 * kDay) weight = 50;
    else if (age < 90 * kDay) weight = 30;
    else weight = 10;
    return static_cast<double>(use.opens) * weight;
}
std::vector<const FileUse*> RankByFrecency(const FileUsage& usage, int64_t now, size_t limit) {
    std::vector<std::pair<double, const FileUse*>> scored;
    scored.reserve(usage.items.size());
    for (const FileUse& f : usage.items) scored.emplace_back(FrecencyScore(f, now), &f);
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first > b.first;
        return a.second->lastUsed > b.second->lastUsed;
    });
    std::vector<const FileUse*> out;
    out.reserve(std::min(limit, scored.size()));
    for (const auto& [score, f] : scored) {
        if (out.size() >= limit) break;
        out.push_back(f);
    }
    return out;
}
// Định dạng (đường dẫn đứng CUỐI vì có thể chứa dấu phẩy):
//   file=<số lần mở>,<lần dùng (Unix giây)>,<đường dẫn>
FileUsage ParseFileUsage(std::string_view text, const PathKeyFn& key) {
    FileUsage usage;
    ForEachKeyValue(text, [&](std::string_view name, const std::string& value) {
        if (name != "file") return;
        const size_t c1 = value.find(',');
        if (c1 == std::string::npos) return;
        const size_t c2 = value.find(',', c1 + 1);
        if (c2 == std::string::npos || c2 + 1 >= value.size()) return;
        FileUse f;
        f.opens = static_cast<uint32_t>(std::strtoul(value.substr(0, c1).c_str(), nullptr, 10));
        f.lastUsed = std::strtoll(value.substr(c1 + 1, c2 - c1 - 1).c_str(), nullptr, 10);
        f.path = Path(value.substr(c2 + 1));
        f.key = key ? key(f.path) : DefaultPathKey(f.path);
        if (f.key.empty() || f.opens == 0 || usage.Find(f.key)) return;   // trùng: giữ dòng đầu
        usage.items.push_back(std::move(f));
    });
    return usage;
}
std::string SerializeFileUsage(const FileUsage& usage) {
    std::ostringstream out;
    for (const FileUse& f : usage.items) {
        if (f.path.Empty() || f.opens == 0) continue;
        Utf8 path = f.path.Str();
        for (char& c : path)
            if (c == '\r' || c == '\n') c = ' ';
        out << "file=" << f.opens << "," << f.lastUsed << "," << path << "\n";
    }
    return out.str();
}
