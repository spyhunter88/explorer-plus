#include "Archive.h"

namespace {

// Đuôi chỉ nén một file, có thể đi sau ".tar" ("src.tar.gz").
constexpr std::string_view kCompressors[] = {"gz", "bz2", "xz", "zst", "lz", "lzma", "z"};
// Đuôi của một gói nhiều file (kể cả dạng viết gộp của ".tar.*").
constexpr std::string_view kContainers[] = {"zip", "zipx", "7z", "rar", "cab", "tar",
                                            "tgz", "tbz",  "tbz2", "txz", "tzst"};

char Lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool EqualsCI(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (Lower(a[i]) != Lower(b[i])) return false;
    return true;
}

template <size_t N>
bool Contains(const std::string_view (&list)[N], std::string_view ext) {
    for (std::string_view e : list)
        if (EqualsCI(e, ext)) return true;
    return false;
}

// Đuôi của `name` (không gồm dấu chấm); rỗng nếu không có đuôi hoặc dấu chấm ở đầu tên.
std::string_view ExtensionOf(std::string_view name) {
    const size_t dot = name.rfind('.');
    return (dot == std::string_view::npos || dot == 0) ? std::string_view{} : name.substr(dot + 1);
}

} // namespace

bool IsArchiveName(std::string_view name) {
    const std::string_view ext = ExtensionOf(name);
    return !ext.empty() && (Contains(kContainers, ext) || Contains(kCompressors, ext));
}

std::string_view ArchiveStem(std::string_view name) {
    const std::string_view ext = ExtensionOf(name);
    if (ext.empty()) return name;
    std::string_view stem = name.substr(0, name.size() - ext.size() - 1);
    if (Contains(kCompressors, ext)) {   // "src.tar.gz" → "src"
        if (EqualsCI(ExtensionOf(stem), "tar")) stem = stem.substr(0, stem.size() - 4);
        return stem;
    }
    return Contains(kContainers, ext) ? stem : name;
}
