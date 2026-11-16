#include "Selection.h"

#include <algorithm>
#include <iterator>
#include <string>

#include "FileSearch.h"   // FoldCaseUtf8

std::optional<size_t> RowOfEntry(const DirectoryView& view, uint32_t entry) {
    const auto& order = view.order;
    auto it = std::find(order.begin(), order.end(), entry);
    if (it == order.end()) return std::nullopt;
    return static_cast<size_t>(it - order.begin());
}

Selection SelectOnly(const DirectoryView& view, size_t row) {
    Selection sel;
    if (row >= view.RowCount()) return sel;
    const uint32_t entry = view.order[row];
    sel.entries = {entry};
    sel.anchor = entry;
    sel.focus = entry;
    return sel;
}

Selection ToggleRow(const DirectoryView& view, const Selection& current, size_t row) {
    if (row >= view.RowCount()) return current;
    const uint32_t entry = view.order[row];
    Selection sel;
    sel.entries = current.entries;
    auto it = std::lower_bound(sel.entries.begin(), sel.entries.end(), entry);
    if (it != sel.entries.end() && *it == entry) sel.entries.erase(it);
    else sel.entries.insert(it, entry);
    sel.anchor = entry;
    sel.focus = entry;
    return sel;
}

Selection FocusRow(const DirectoryView& view, const Selection& current, size_t row, bool extend) {
    if (row >= view.RowCount()) return current;
    const uint32_t entry = view.order[row];
    std::optional<size_t> anchorRow;
    if (extend && current.anchor) anchorRow = RowOfEntry(view, *current.anchor);
    if (!anchorRow) return SelectOnly(view, row);
    Selection sel;
    const size_t a = std::min(*anchorRow, row), b = std::max(*anchorRow, row);
    for (size_t r = a; r <= b; ++r) sel.entries.push_back(view.order[r]);
    std::sort(sel.entries.begin(), sel.entries.end());
    sel.anchor = current.anchor;
    sel.focus = entry;
    return sel;
}

Selection SelectAllRows(const DirectoryView& view, const Selection& current) {
    Selection sel;
    sel.entries = view.order;
    std::sort(sel.entries.begin(), sel.entries.end());
    sel.anchor = current.anchor;
    sel.focus = current.focus;
    return sel;
}

Selection ClearKeepFocus(const Selection& current) {
    Selection sel;
    sel.focus = current.focus;
    sel.anchor = current.focus;
    return sel;
}

Selection ApplyMarquee(const std::vector<uint32_t>& base, const std::vector<uint32_t>& inside, bool toggle,
                       std::optional<uint32_t> currentFocus) {
    std::vector<uint32_t> hit = inside;
    std::sort(hit.begin(), hit.end());
    Selection sel;
    if (toggle) {
        std::set_symmetric_difference(base.begin(), base.end(), hit.begin(), hit.end(), std::back_inserter(sel.entries));
    } else {
        std::set_union(base.begin(), base.end(), hit.begin(), hit.end(), std::back_inserter(sel.entries));
    }
    sel.focus = inside.empty() ? currentFocus : std::optional<uint32_t>(inside.front());
    sel.anchor = sel.focus;
    return sel;
}

std::optional<size_t> MoveTarget(const DirectoryView& view, const Selection& current, long delta) {
    const size_t rows = view.RowCount();
    if (rows == 0) return std::nullopt;
    std::optional<size_t> at;
    if (current.focus) at = RowOfEntry(view, *current.focus);
    if (!at) return delta > 0 ? 0 : rows - 1;
    const long long target = static_cast<long long>(*at) + delta;
    return static_cast<size_t>(std::clamp<long long>(target, 0, static_cast<long long>(rows) - 1));
}

std::optional<size_t> TypeAheadRow(const DirectoryView& view, const Selection& current, std::string_view foldedPrefix,
                                   bool restart) {
    const size_t rows = view.RowCount();
    if (rows == 0 || foldedPrefix.empty()) return std::nullopt;
    size_t start = 0;
    if (current.focus)
        if (auto r = RowOfEntry(view, *current.focus)) start = restart ? *r + 1 : *r;
    std::string name;
    for (size_t i = 0; i < rows; ++i) {
        const size_t row = (start + i) % rows;
        const std::string_view raw = view.RowName(row);
        if (raw.size() < foldedPrefix.size()) continue;
        name.assign(raw.substr(0, foldedPrefix.size()));   // FoldCaseUtf8 giữ nguyên độ dài byte
        FoldCaseUtf8(name);
        if (name == foldedPrefix) return row;
    }
    return std::nullopt;
}
