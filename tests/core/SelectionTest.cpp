// Kiểm tra quy tắc chọn mục (Selection.h) trên một view dựng tay.

#include <memory>
#include <string>
#include <vector>

#include "FileSearch.h"
#include "Selection.h"

#include "TestHarness.h"

namespace {

// View có các tên theo thứ tự hiển thị `rows`; entry i = tên thứ i trong `names` (thứ tự trong snapshot).
DirectoryView MakeView(const std::vector<std::string>& names, const std::vector<uint32_t>& order) {
    auto snap = std::make_shared<DirectorySnapshot>();
    for (const std::string& n : names) {
        FileEntry e;
        e.nameOffset = static_cast<uint32_t>(snap->nameArena.size());
        e.nameLength = static_cast<uint16_t>(n.size());
        snap->nameArena += n;
        snap->entries.push_back(e);
    }
    DirectoryView v;
    v.snapshot = snap;
    v.order = order;
    return v;
}

// 5 mục, hiển thị theo thứ tự entry 4, 2, 0, 3, 1.
DirectoryView Sample() {
    return MakeView({"alpha", "beta", "Café", "delta", "ÉCOLE"}, {4, 2, 0, 3, 1});
}

using E = std::vector<uint32_t>;

} // namespace

TEST(Sel_SelectOnlyAndToggle) {
    const DirectoryView v = Sample();
    Selection s = SelectOnly(v, 1);   // hàng 1 = entry 2
    CHECK(s.entries == E{2});
    CHECK(s.anchor == 2u && s.focus == 2u);
    s = ToggleRow(v, s, 3);           // + entry 3
    CHECK(s.entries == E({2, 3}));
    CHECK(s.focus == 3u);
    s = ToggleRow(v, s, 1);           // bỏ entry 2
    CHECK(s.entries == E{3});
}

TEST(Sel_ShiftRangeBothDirections) {
    const DirectoryView v = Sample();
    Selection s = SelectOnly(v, 3);              // anchor = entry 3 (hàng 3)
    s = FocusRow(v, s, 1, true);                 // hàng 1..3 = entry 2, 0, 3
    CHECK(s.entries == E({0, 2, 3}));
    CHECK(s.anchor == 3u && s.focus == 2u);
    s = FocusRow(v, s, 4, true);                 // hàng 3..4 = entry 3, 1
    CHECK(s.entries == E({1, 3}));
    CHECK(s.anchor == 3u);
}

TEST(Sel_ShiftWithHiddenAnchorActsLikeClick) {
    const DirectoryView full = Sample();
    Selection s = SelectOnly(full, 0);                       // anchor = entry 4
    const DirectoryView filtered = MakeView({"alpha", "beta", "Café", "delta", "ÉCOLE"}, {2, 0, 3});   // 4 bị lọc
    s = FocusRow(filtered, s, 2, true);
    CHECK(s.entries == E{3});
    CHECK(s.anchor == 3u);
}

TEST(Sel_SelectAllAndClear) {
    const DirectoryView v = Sample();
    Selection s = SelectOnly(v, 2);
    s = SelectAllRows(v, s);
    CHECK(s.entries == E({0, 1, 2, 3, 4}));
    CHECK(s.focus == 0u);
    s = ClearKeepFocus(s);
    CHECK(s.entries.empty());
    CHECK(s.focus == 0u && s.anchor == 0u);
}

TEST(Sel_Marquee) {
    const E base{1, 4};
    Selection s = ApplyMarquee(base, {2, 4}, false, 9u);   // hợp
    CHECK(s.entries == E({1, 2, 4}));
    CHECK(s.focus == 2u);
    s = ApplyMarquee(base, {2, 4}, true, 9u);              // Ctrl: đảo
    CHECK(s.entries == E({1, 2}));
    s = ApplyMarquee({}, {}, false, 9u);                   // khung rỗng: giữ focus
    CHECK(s.entries.empty());
    CHECK(s.focus == 9u);
}

TEST(Sel_MoveTarget) {
    const DirectoryView v = Sample();
    Selection none;
    CHECK(MoveTarget(v, none, 1) == 0u);
    CHECK(MoveTarget(v, none, -1) == 4u);
    const Selection s = SelectOnly(v, 2);
    CHECK(MoveTarget(v, s, 1) == 3u);
    CHECK(MoveTarget(v, s, -10) == 0u);
    CHECK(MoveTarget(v, s, 100) == 4u);
    CHECK(!MoveTarget(MakeView({}, {}), s, 1).has_value());
}

TEST(Sel_TypeAhead) {
    const DirectoryView v = MakeView({"apple", "Banana", "avocado", "Été", "été2"}, {0, 1, 2, 3, 4});
    auto fold = [](std::string s) {
        FoldCaseUtf8(s);
        return s;
    };
    Selection s;
    CHECK(TypeAheadRow(v, s, fold("B"), true) == 1u);       // không phân biệt hoa thường
    s = SelectOnly(v, 0);
    CHECK(TypeAheadRow(v, s, fold("a"), true) == 2u);       // gõ lại cùng chữ: sang mục kế tiếp
    CHECK(TypeAheadRow(v, s, fold("ap"), false) == 0u);     // đang gõ tiếp: tìm từ chính focus
    s = SelectOnly(v, 3);
    CHECK(TypeAheadRow(v, s, fold("É"), true) == 4u);       // tiếng Việt / Latin có dấu, quay vòng
    CHECK(!TypeAheadRow(v, s, fold("zz"), true).has_value());
}
