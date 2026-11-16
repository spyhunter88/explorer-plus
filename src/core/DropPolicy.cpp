#include "DropPolicy.h"

#include <algorithm>

#include "ports/IFileSystem.h"

namespace {

bool Allows(uint8_t mask, DropEffect e) { return (mask & static_cast<uint8_t>(e)) != 0; }

} // namespace

DropEffect DecideDropEffect(const Path& targetDir, const std::vector<Path>& sources, const DropQuery& q,
                            const IFileSystem& fs) {
    if (sources.empty()) return DropEffect::None;
    if (targetDir.Empty()) {
        return Allows(q.allowed, DropEffect::Link)   ? DropEffect::Link
               : Allows(q.allowed, DropEffect::Copy) ? DropEffect::Copy
                                                     : DropEffect::None;
    }

    const Utf8 target = fs.PathKey(targetDir);
    for (const Path& p : sources) {
        const Utf8 key = fs.PathKey(p);
        if (key == target || IsUnderKey(target, key)) return DropEffect::None;   // vào chính nó / thư mục con
    }

    DropEffect want;
    if (q.ctrl) want = DropEffect::Copy;
    else if (q.shift) want = DropEffect::Move;
    else if (q.alt) want = DropEffect::Copy;
    else {
        const Utf8 source = fs.PathKey(sources.front());
        const size_t rt = PathRootLength(target), rs = PathRootLength(source);
        want = rt > 0 && target.compare(0, rt, source, 0, rs) == 0 ? DropEffect::Move : DropEffect::Copy;
    }
    if (!Allows(q.allowed, want))
        want = Allows(q.allowed, DropEffect::Copy)   ? DropEffect::Copy
               : Allows(q.allowed, DropEffect::Move) ? DropEffect::Move
                                                     : DropEffect::None;

    if (want == DropEffect::Move) {   // di chuyển vào đúng thư mục đang chứa: không làm gì
        const bool allThere = std::all_of(sources.begin(), sources.end(), [&](const Path& p) {
            const auto parent = p.Parent();
            return parent && fs.PathKey(*parent) == target;
        });
        if (allThere) return DropEffect::None;
    }
    return want;
}
