#include "FileSearch.h"

#include <algorithm>
#include <chrono>
#include <deque>

namespace {

// ---------------------------------------------------------------------------------------------
// Fold chữ hoa → thường (giữ nguyên độ dài UTF-8)
// ---------------------------------------------------------------------------------------------

char32_t LowerCodePoint(char32_t c) {
    if (c < 0x80) return (c >= 'A' && c <= 'Z') ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 0x20;                      // Latin-1
    if (c >= 0x100 && c <= 0x137 && c != 0x130 && c != 0x131) return c | 1;         // Latin mở rộng A
    if (c >= 0x139 && c <= 0x148) return (c & 1) ? c + 1 : c;
    if (c >= 0x14A && c <= 0x177) return c | 1;
    if (c == 0x178) return 0xFF;
    if (c >= 0x179 && c <= 0x17E) return (c & 1) ? c + 1 : c;
    if (c == 0x1A0 || c == 0x1AF) return c + 1;                                      // Ơ, Ư
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2) return c + 0x20;                     // Hy Lạp
    if (c >= 0x410 && c <= 0x42F) return c + 0x20;                                   // Cyrillic
    if (c >= 0x400 && c <= 0x40F) return c + 0x50;
    if ((c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF)) return c | 1;  // Latin mở rộng bổ sung
    return c;
}

bool IsCont(unsigned char b) { return (b & 0xC0) == 0x80; }

// Đường biên ký tự UTF-8 gần nhất ≤ pos.
size_t BackToBoundary(std::string_view s, size_t pos) {
    while (pos > 0 && pos < s.size() && IsCont(static_cast<unsigned char>(s[pos]))) --pos;
    return pos;
}

bool HasWildcard(std::string_view p) { return p.find_first_of("*?") != std::string_view::npos; }

// Wildcard trên chuỗi UTF-8 đã fold: '*' = chuỗi bất kỳ, '?' = đúng một ký tự (một code point).
bool WildMatch(std::string_view s, std::string_view p) {
    size_t si = 0, pi = 0, starP = std::string_view::npos, starS = 0;
    auto skipChar = [&](size_t i) {
        ++i;
        while (i < s.size() && IsCont(static_cast<unsigned char>(s[i]))) ++i;
        return i;
    };
    while (si < s.size()) {
        if (pi < p.size() && p[pi] == '*') {
            starP = pi++;
            starS = si;
        } else if (pi < p.size() && p[pi] == '?') {
            ++pi;
            si = skipChar(si);
        } else if (pi < p.size() && p[pi] == s[si]) {
            ++pi;
            ++si;
        } else if (starP != std::string_view::npos) {
            pi = starP + 1;
            starS = skipChar(starS);
            si = starS;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

std::string_view Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// Các mẫu tên đã fold và tách theo ';'.
std::vector<std::string> SplitPatterns(std::string_view pattern) {
    std::vector<std::string> out;
    while (!pattern.empty()) {
        const size_t semi = pattern.find(';');
        const std::string_view part = Trim(pattern.substr(0, semi));
        if (!part.empty()) {
            std::string p(part);
            FoldCaseUtf8(p);
            out.push_back(std::move(p));
        }
        if (semi == std::string_view::npos) break;
        pattern.remove_prefix(semi + 1);
    }
    return out;
}

bool MatchFolded(std::string_view foldedName, const std::vector<std::string>& patterns) {
    if (patterns.empty()) return true;
    for (const std::string& p : patterns) {
        if (HasWildcard(p) ? WildMatch(foldedName, p) : foldedName.find(p) != std::string_view::npos) return true;
    }
    return false;
}

void AppendUtf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// ---------------------------------------------------------------------------------------------
// Tìm chuỗi trong nội dung một file
// ---------------------------------------------------------------------------------------------

// Nhận các khối byte thô, đoán mã hoá ở khối đầu (BOM UTF-8 / UTF-16; có byte 0 → file nhị phân, bỏ),
// đổi về UTF-8 rồi tìm `needle`, kể cả khi chỗ khớp nằm vắt qua hai khối.
class ContentMatcher {
public:
    ContentMatcher(std::string_view needle, bool caseSensitive) : needle_(needle), caseSensitive_(caseSensitive) {
        if (!caseSensitive_) FoldCaseUtf8(needle_);
    }

    // false: dừng đọc (đã khớp hoặc file nhị phân).
    bool Feed(std::string_view chunk) {
        if (first_) {
            first_ = false;
            if (chunk.size() >= 2 && static_cast<unsigned char>(chunk[0]) == 0xFF &&
                static_cast<unsigned char>(chunk[1]) == 0xFE) {
                encoding_ = Encoding::Utf16Le;
                chunk.remove_prefix(2);
            } else if (chunk.size() >= 2 && static_cast<unsigned char>(chunk[0]) == 0xFE &&
                       static_cast<unsigned char>(chunk[1]) == 0xFF) {
                encoding_ = Encoding::Utf16Be;
                chunk.remove_prefix(2);
            } else {
                if (chunk.size() >= 3 && chunk.substr(0, 3) == "\xEF\xBB\xBF") chunk.remove_prefix(3);
                const std::string_view head = chunk.substr(0, 8192);
                if (head.find('\0') != std::string_view::npos) {
                    binary_ = true;
                    return false;
                }
            }
        }
        if (encoding_ == Encoding::Utf8) return Search(chunk);
        std::string text;
        DecodeUtf16(chunk, text);
        return Search(text);
    }

    bool Found() const { return found_; }
    bool Binary() const { return binary_; }
    uint32_t Line() const { return line_; }
    // Gọi sau khi đọc xong file (dòng cuối không có '\n').
    const std::string& Snippet() {
        if (found_ && snippet_.empty()) MakeSnippet(matchPos_);
        return snippet_;
    }

private:
    enum class Encoding { Utf8, Utf16Le, Utf16Be };

    void DecodeUtf16(std::string_view chunk, std::string& out) {
        out.reserve(chunk.size() / 2 + 4);
        for (char ch : chunk) {
            pending_[pendingCount_++] = static_cast<unsigned char>(ch);
            if (pendingCount_ < 2) continue;
            pendingCount_ = 0;
            const char16_t u = encoding_ == Encoding::Utf16Le ? static_cast<char16_t>(pending_[0] | (pending_[1] << 8))
                                                              : static_cast<char16_t>((pending_[0] << 8) | pending_[1]);
            if (u >= 0xD800 && u <= 0xDBFF) {
                highSurrogate_ = u;
                continue;
            }
            char32_t c = u;
            if (u >= 0xDC00 && u <= 0xDFFF) {
                if (!highSurrogate_) continue;
                c = 0x10000 + ((static_cast<char32_t>(highSurrogate_) - 0xD800) << 10) + (u - 0xDC00);
            }
            highSurrogate_ = 0;
            AppendUtf8(out, c);
        }
    }

    bool Search(std::string_view text) {
        if (needle_.empty()) return false;
        window_.append(text);
        if (found_) return !SnippetReady();   // đã khớp: chỉ đọc thêm cho đủ dòng chứa chỗ khớp
        std::string foldedStorage;
        std::string_view hay = window_;
        if (!caseSensitive_) {
            foldedStorage = window_;
            FoldCaseUtf8(foldedStorage);
            hay = foldedStorage;
        }
        const size_t pos = hay.find(needle_);
        if (pos != std::string_view::npos) {
            found_ = true;
            matchPos_ = pos;
            line_ = lineBase_ + static_cast<uint32_t>(std::count(window_.begin(), window_.begin() + pos, '\n'));
            return !SnippetReady();
        }
        // Giữ lại needle-1 byte cuối (bắt chỗ khớp vắt qua khối sau) và phần đầu dòng hiện tại (để trích đoạn).
        const size_t lastNl = window_.rfind('\n');
        const size_t lineTail = lastNl == std::string::npos ? window_.size() : window_.size() - lastNl - 1;
        const size_t keep = std::min(window_.size(), std::max(needle_.size() - 1, std::min<size_t>(lineTail, kBefore)));
        const size_t cut = window_.size() - keep;
        lineBase_ += static_cast<uint32_t>(std::count(window_.begin(), window_.begin() + cut, '\n'));
        window_.erase(0, cut);
        return true;
    }

    // Đã có hết dòng chứa chỗ khớp (hoặc đủ dài để cắt)?
    bool SnippetReady() {
        if (window_.find('\n', matchPos_) == std::string::npos && window_.size() - matchPos_ < kTotal) return false;
        MakeSnippet(matchPos_);
        return true;
    }

    static constexpr size_t kBefore = 40, kTotal = 160;

    void MakeSnippet(size_t pos) {
        const std::string_view w = window_;
        size_t start = w.rfind('\n', pos);
        start = start == std::string_view::npos ? 0 : start + 1;
        bool cutBefore = false;
        if (pos - start > kBefore) {
            start = BackToBoundary(w, pos - kBefore);
            cutBefore = true;
        }
        size_t end = w.find('\n', pos);
        if (end == std::string_view::npos) end = w.size();
        bool cutAfter = false;
        if (end - start > kTotal) {
            end = BackToBoundary(w, start + kTotal);
            cutAfter = true;
        }
        std::string s(w.substr(start, end - start));
        for (char& ch : s)
            if (ch == '\t' || ch == '\r') ch = ' ';
        const std::string_view t = Trim(s);
        snippet_ = (cutBefore ? "…" : "") + std::string(t) + (cutAfter ? "…" : "");
    }

    std::string needle_;
    bool        caseSensitive_;
    bool        first_ = true;
    bool        binary_ = false;
    bool        found_ = false;
    Encoding    encoding_ = Encoding::Utf8;
    unsigned char pending_[2]{};
    int         pendingCount_ = 0;
    char16_t    highSurrogate_ = 0;
    std::string window_;
    uint32_t    lineBase_ = 1;
    uint32_t    line_ = 0;
    size_t      matchPos_ = 0;
    std::string snippet_;
};

} // namespace

void FoldCaseUtf8(std::string& s) {
    const size_t n = s.size();
    for (size_t i = 0; i < n;) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80) {
            if (b0 >= 'A' && b0 <= 'Z') s[i] = static_cast<char>(b0 + 32);
            ++i;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < n && IsCont(static_cast<unsigned char>(s[i + 1]))) {
            const char32_t c = (static_cast<char32_t>(b0 & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
            const char32_t l = LowerCodePoint(c);
            if (l != c && l >= 0x80 && l < 0x800) {
                s[i] = static_cast<char>(0xC0 | (l >> 6));
                s[i + 1] = static_cast<char>(0x80 | (l & 0x3F));
            }
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n && IsCont(static_cast<unsigned char>(s[i + 1])) &&
                   IsCont(static_cast<unsigned char>(s[i + 2]))) {
            const char32_t c = (static_cast<char32_t>(b0 & 0x0F) << 12) |
                               (static_cast<char32_t>(static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                               (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            const char32_t l = LowerCodePoint(c);
            if (l != c && l >= 0x800 && l < 0x10000) {
                s[i] = static_cast<char>(0xE0 | (l >> 12));
                s[i + 1] = static_cast<char>(0x80 | ((l >> 6) & 0x3F));
                s[i + 2] = static_cast<char>(0x80 | (l & 0x3F));
            }
            i += 3;
        } else {
            ++i;   // byte lẻ / ký tự 4 byte: giữ nguyên
        }
    }
}

bool MatchNamePattern(std::string_view name, std::string_view pattern) {
    std::string folded(name);
    FoldCaseUtf8(folded);
    return MatchFolded(folded, SplitPatterns(pattern));
}

SearchEnd RunFileSearch(IFileSystem& fs, const SearchOptions& options, const CancellationToken& cancel,
                        const SearchReport& report) {
    using Clock = std::chrono::steady_clock;
    const std::vector<std::string> patterns = SplitPatterns(options.namePattern);
    const bool byContent = !options.contentText.empty();

    SearchProgress progress;
    std::vector<SearchHit> batch;
    auto lastReport = Clock::now();
    auto flush = [&](bool force) {
        const auto now = Clock::now();
        if (!force && batch.size() < 500 && now - lastReport < std::chrono::milliseconds(100)) return;
        lastReport = now;
        report(std::move(batch), progress);
        batch.clear();
    };
    auto addHit = [&](SearchHit&& hit) -> bool {
        batch.push_back(std::move(hit));
        ++progress.hits;
        return progress.hits < options.maxResults;
    };

    struct Pending {
        Path dir;
        int  depth;
    };
    SearchEnd end = SearchEnd::Completed;
    for (const Path& root : options.roots) {
        std::deque<Pending> queue{{root, 0}};
        while (!queue.empty()) {
            if (cancel.IsCancelled()) {
                end = SearchEnd::Cancelled;
                goto done;
            }
            const Pending cur = std::move(queue.front());
            queue.pop_front();
            progress.current = cur.dir;
            auto snap = fs.Enumerate(cur.dir, cancel);
            if (!snap) {
                if (snap.Error().code == FsErrorCode::Cancelled) {
                    end = SearchEnd::Cancelled;
                    goto done;
                }
                ++progress.errors;
                flush(false);
                continue;
            }
            ++progress.foldersScanned;
            const DirectorySnapshot& s = *snap;
            const bool descend = options.maxDepth < 0 || cur.depth < options.maxDepth;
            std::string folded;
            for (const FileEntry& e : s.entries) {
                if (cancel.IsCancelled()) {
                    end = SearchEnd::Cancelled;
                    goto done;
                }
                if (!options.includeHidden && (e.flags & (EntryFlag_Hidden | EntryFlag_System)) == (EntryFlag_Hidden | EntryFlag_System))
                    continue;   // file hệ thống ẩn (pagefile, $Recycle.Bin...) luôn bỏ khi không xem file ẩn
                if (!options.includeHidden && e.IsHidden()) continue;
                const std::string_view name = s.Name(e);
                const Path path = s.path.Join(name);
                if (e.IsDirectory()) {
                    const bool intoPackage = options.descendPackages || (e.flags & EntryFlag_Package) == 0;
                    if (descend && intoPackage && (e.flags & EntryFlag_Symlink) == 0) queue.push_back({path, cur.depth + 1});
                    if (byContent || !options.includeFolders) continue;
                } else {
                    ++progress.filesScanned;
                }
                folded.assign(name);
                FoldCaseUtf8(folded);
                if (!MatchFolded(folded, patterns)) continue;
                if (options.nameFilter && !options.nameFilter(name)) continue;

                SearchHit hit;
                hit.path = path;
                hit.directory = e.IsDirectory();
                hit.size = e.size;
                hit.modifiedTime = e.modifiedTime;
                hit.depth = cur.depth;
                hit.flags = e.flags;
                hit.iconClass = e.iconClass;
                if (byContent) {
                    if (e.size == 0 || e.size > options.maxContentBytes) continue;
                    // Placeholder cloud / điện thoại: đọc nội dung = tải cả file về. Không bao giờ tự làm việc đó.
                    if (e.flags & EntryFlag_Offline) continue;
                    ContentMatcher matcher(options.contentText, options.caseSensitive);
                    auto read = fs.ReadContent(
                        path, options.maxContentBytes,
                        [&](std::string_view chunk) {
                            progress.contentBytes += chunk.size();
                            return matcher.Feed(chunk);
                        },
                        cancel);
                    if (!read) {
                        if (read.Error().code == FsErrorCode::Cancelled) {
                            end = SearchEnd::Cancelled;
                            goto done;
                        }
                        ++progress.errors;
                    }
                    if (!matcher.Found()) {
                        flush(false);
                        continue;
                    }
                    hit.line = matcher.Line();
                    hit.snippet = matcher.Snippet();
                }
                if (!addHit(std::move(hit))) {
                    end = SearchEnd::LimitReached;
                    goto done;
                }
                flush(false);
            }
            flush(false);
        }
    }
done:
    progress.current = Path();
    flush(true);
    return end;
}
