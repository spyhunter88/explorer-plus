#include "RecentFilter.h"

#include <algorithm>

#include "FileSearch.h"   // FoldCaseUtf8
#include "ports/IFileSystem.h"

std::vector<Utf8> ParseTypeList(std::string_view text) {
    std::vector<Utf8> out;
    Utf8 cur;
    auto flush = [&] {
        if (cur.empty()) return;
        FoldCaseUtf8(cur);
        out.push_back(cur[0] == '.' ? cur : "." + cur);
        cur.clear();
    };
    for (char c : text) {
        if (c == ';' || c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '\r') flush();
        else if (c != '*') cur.push_back(c);
    }
    flush();
    return out;
}

std::vector<KnownPlace> FilterRecent(const std::vector<KnownPlace>& all, const RecentRules& rules, const IFileSystem& fs) {
    const std::vector<Utf8> types = ParseTypeList(rules.ignoreTypes);
    std::vector<Utf8> ignore, hidden;
    for (const Path& p : rules.ignorePaths) ignore.push_back(fs.PathKey(p));
    for (const Path& p : rules.hidden) hidden.push_back(fs.PathKey(p));
    const size_t maxCount = std::max<size_t>(1, rules.maxCount);

    std::vector<KnownPlace> out;
    for (const KnownPlace& r : all) {
        if (out.size() >= maxCount) break;
        if (rules.show == RecentShow::FilesOnly && r.directory) continue;
        if (rules.show == RecentShow::FoldersOnly && !r.directory) continue;
        const Utf8 key = fs.PathKey(r.path);
        if (std::find(hidden.begin(), hidden.end(), key) != hidden.end()) continue;
        if (std::any_of(ignore.begin(), ignore.end(), [&](const Utf8& p) { return key == p || IsUnderKey(key, p); }))
            continue;
        if (!r.directory && !types.empty()) {
            Utf8 name(r.path.FileName());
            FoldCaseUtf8(name);
            const bool match = std::any_of(types.begin(), types.end(), [&](const Utf8& t) {
                return name.size() > t.size() && name.compare(name.size() - t.size(), t.size(), t) == 0;
            });
            if (match) continue;
        }
        out.push_back(r);
    }
    return out;
}
