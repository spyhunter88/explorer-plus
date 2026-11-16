#include "model/Path.h"

#include <algorithm>

namespace {

bool IsAsciiAlpha(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

std::string_view TrimTrailingSlashes(std::string_view s, size_t rootLen) noexcept {
    while (s.size() > rootLen && s.back() == '/') s.remove_suffix(1);
    return s;
}

} // namespace

size_t PathRootLength(std::string_view p) noexcept {
    // UNC: //server/share[/]
    if (p.size() >= 2 && p[0] == '/' && p[1] == '/') {
        const size_t serverEnd = p.find('/', 2);
        if (serverEnd == std::string_view::npos) return p.size();
        const size_t shareEnd = p.find('/', serverEnd + 1);
        if (shareEnd == std::string_view::npos) return p.size();
        return shareEnd + 1;
    }
    // Ổ đĩa Windows: C:/ hoặc C:
    if (p.size() >= 2 && IsAsciiAlpha(p[0]) && p[1] == ':') {
        return (p.size() >= 3 && p[2] == '/') ? 3 : 2;
    }
    // POSIX
    if (!p.empty() && p[0] == '/') return 1;
    return 0;
}

bool Path::IsRoot() const {
    const size_t rl = PathRootLength(value_);
    return rl > 0 && TrimTrailingSlashes(value_, rl).size() <= rl;
}

std::optional<Path> Path::Parent() const {
    const size_t rl = PathRootLength(value_);
    const std::string_view s = TrimTrailingSlashes(value_, rl);
    if (s.size() <= rl) return std::nullopt;

    const size_t pos = s.find_last_of('/');
    if (pos == std::string_view::npos || pos < rl) {
        if (rl == 0) return std::nullopt;
        return Path(Utf8(s.substr(0, rl)));
    }
    return Path(Utf8(s.substr(0, pos)));
}

std::string_view Path::FileName() const {
    const size_t rl = PathRootLength(value_);
    const std::string_view s = TrimTrailingSlashes(value_, rl);
    if (s.size() <= rl) return {};

    const size_t pos = s.find_last_of('/');
    const size_t start = (pos == std::string_view::npos) ? rl : std::max(rl, pos + 1);
    return s.substr(start);
}

Utf8 DefaultPathKey(const Path& path) {
    const size_t rl = PathRootLength(path.Str());
    return Utf8(TrimTrailingSlashes(path.Str(), rl));
}

bool IsUnderKey(std::string_view c, std::string_view p) noexcept {
    if (p.empty() || c.size() <= p.size() || c.compare(0, p.size(), p) != 0) return false;
    return p.back() == '/' || c[p.size()] == '/';
}

Path Path::Join(std::string_view name) const {
    if (value_.empty()) return Path(Utf8(name));
    Utf8 out = value_;
    if (out.back() != '/') out.push_back('/');
    out.append(name);
    return Path(std::move(out));
}
