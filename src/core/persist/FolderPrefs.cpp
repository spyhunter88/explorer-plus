#include "persist/FolderPrefs.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

#include "persist/KeyValue.h"

namespace {

char ColumnChar(SortColumn c) {
    switch (c) {
    case SortColumn::Extension: return 'e';
    case SortColumn::Size: return 's';
    case SortColumn::Modified: return 'm';
    case SortColumn::Name: break;
    }
    return 'n';
}

SortColumn ColumnFromChar(char c) {
    switch (c) {
    case 'e': return SortColumn::Extension;
    case 's': return SortColumn::Size;
    case 'm': return SortColumn::Modified;
    default: return SortColumn::Name;
    }
}

} // namespace

const FolderPref* FolderPrefs::Find(std::string_view key) const {
    for (const FolderPref& f : items)
        if (f.key == key) return &f;
    return nullptr;
}

std::optional<SortSpec> FolderPrefs::SortFor(std::string_view key) const {
    const FolderPref* f = Find(key);
    if (!f || !f->hasSort) return std::nullopt;
    return f->sort;
}

FolderPref& FolderPrefs::Ensure(const Path& path, Utf8 key) {
    for (FolderPref& f : items) {
        if (f.key != key) continue;
        f.path = path;   // dạng hoa/thường mới nhất người dùng thấy
        f.stamp = clock++;
        return f;
    }
    FolderPref f;
    f.key = std::move(key);
    f.path = path;
    f.stamp = clock++;
    items.push_back(std::move(f));
    return items.back();
}

void FolderPrefs::NoteOpens(const Path& path, Utf8 key, uint32_t times) {
    if (path.Empty() || key.empty() || times == 0) return;
    FolderPref& f = Ensure(path, std::move(key));
    // Trần: đếm để so "hay dùng", không cần số chính xác, và không được tràn.
    f.opens = static_cast<uint32_t>(std::min<uint64_t>(0xFFFFFFFFull, static_cast<uint64_t>(f.opens) + times));
}

void FolderPrefs::SetSort(const Path& path, Utf8 key, const SortSpec& sort) {
    if (path.Empty() || key.empty()) return;
    FolderPref& f = Ensure(path, std::move(key));
    f.sort = sort;
    f.hasSort = true;
}

void FolderPrefs::Prune(const std::vector<Utf8>& keep, size_t maxItems) {
    if (items.size() <= maxItems) return;

    auto protected_ = [&](const FolderPref& f) {
        return std::find(keep.begin(), keep.end(), f.key) != keep.end();
    };
    // Xếp hạng các mục KHÔNG được bảo vệ: hay dùng trước, rồi dùng gần đây, rồi có thiết lập riêng.
    std::vector<const FolderPref*> rest;
    size_t kept = 0;
    for (const FolderPref& f : items) {
        if (protected_(f)) ++kept;
        else rest.push_back(&f);
    }
    if (kept >= maxItems) {
        rest.clear();   // chỗ đã hết: chỉ giữ phần được bảo vệ
    } else {
        std::stable_sort(rest.begin(), rest.end(), [](const FolderPref* a, const FolderPref* b) {
            if (a->opens != b->opens) return a->opens > b->opens;
            if (a->stamp != b->stamp) return a->stamp > b->stamp;
            return a->hasSort && !b->hasSort;
        });
        rest.resize(std::min(rest.size(), maxItems - kept));
    }

    std::vector<FolderPref> out;
    out.reserve(std::min(items.size(), maxItems));
    for (const FolderPref& f : items)
        if (protected_(f) || std::find(rest.begin(), rest.end(), &f) != rest.end()) out.push_back(f);
    items = std::move(out);
}

// Định dạng (mỗi dòng một khoá; đường dẫn đứng CUỐI vì có thể chứa dấu phẩy):
//   clock=42
//   folder=<cột n/e/s/m><a/d (tăng/giảm)><f/x (thư mục trước hay không)>,<số lần mở>,<lần dùng>,<đường dẫn>
//   open=<số lần mở>,<lần dùng>,<đường dẫn>            (thư mục đã mở nhưng chưa đổi kiểu sắp xếp)
FolderPrefs ParseFolderPrefs(std::string_view text, const PathKeyFn& key) {
    FolderPrefs prefs;
    ForEachKeyValue(text, [&](std::string_view name, const std::string& value) {
        if (name == "clock") {
            prefs.clock = std::max<uint64_t>(1, std::strtoull(value.c_str(), nullptr, 10));
            return;
        }
        const bool sorted = name == "folder";
        if (!sorted && name != "open") return;

        FolderPref f;
        size_t pos = 0;
        auto field = [&]() -> std::string_view {
            if (pos > value.size()) return {};
            const size_t comma = value.find(',', pos);
            const size_t end = comma == std::string::npos ? value.size() : comma;
            std::string_view out(value.data() + pos, end - pos);
            pos = end + 1;
            return out;
        };
        if (sorted) {
            const std::string_view spec = field();
            if (spec.size() < 3) return;
            f.sort.column = ColumnFromChar(spec[0]);
            f.sort.descending = spec[1] == 'd';
            f.sort.directoriesFirst = spec[2] != 'x';
            f.hasSort = true;
        }
        const std::string opens(field()), stamp(field());
        if (pos > value.size()) return;
        const std::string_view path = std::string_view(value).substr(pos);
        if (path.empty()) return;
        f.opens = static_cast<uint32_t>(std::strtoul(opens.c_str(), nullptr, 10));
        f.stamp = std::strtoull(stamp.c_str(), nullptr, 10);
        f.path = Path(Utf8(path));
        f.key = key ? key(f.path) : DefaultPathKey(f.path);
        if (f.key.empty() || prefs.Find(f.key)) return;   // trùng: giữ dòng đầu
        prefs.clock = std::max(prefs.clock, f.stamp + 1);
        prefs.items.push_back(std::move(f));
    });
    return prefs;
}

std::string SerializeFolderPrefs(const FolderPrefs& prefs) {
    std::ostringstream out;
    out << "clock=" << prefs.clock << "\n";
    for (const FolderPref& f : prefs.items) {
        if (f.path.Empty()) continue;
        Utf8 path = f.path.Str();
        for (char& c : path)
            if (c == '\r' || c == '\n') c = ' ';
        if (f.hasSort) {
            out << "folder=" << ColumnChar(f.sort.column) << (f.sort.descending ? 'd' : 'a')
                << (f.sort.directoriesFirst ? 'f' : 'x') << ",";
        } else {
            out << "open=";
        }
        out << f.opens << "," << f.stamp << "," << path << "\n";
    }
    return out.str();
}
