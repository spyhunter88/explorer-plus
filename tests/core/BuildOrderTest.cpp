// Kiểm tra BuildOrder: sắp xếp tự nhiên, thư mục trước, cột, chiều, lọc.

#include <initializer_list>
#include <string>
#include <vector>

#include "VirtualFS.h"

#include "TestHarness.h"

namespace {

struct Item {
    const char* name;
    bool        dir = false;
    uint64_t    size = 0;
    int64_t     mtime = 0;
    uint16_t    flags = 0;
};

DirectorySnapshot Make(std::initializer_list<Item> items) {
    DirectorySnapshot s;
    s.path = Path("/t");
    for (const Item& it : items) {
        const std::string_view name(it.name);
        FileEntry e;
        e.nameOffset = static_cast<uint32_t>(s.nameArena.size());
        e.nameLength = static_cast<uint16_t>(name.size());
        e.flags = static_cast<uint16_t>(it.flags | (it.dir ? EntryFlag_Directory : 0));
        e.size = it.size;
        e.modifiedTime = it.mtime;
        s.nameArena.append(name);
        s.entries.push_back(e);
    }
    return s;
}

std::vector<std::string> Names(const DirectorySnapshot& s, const SortSpec& sort = {},
                               const FilterSpec& filter = {}) {
    std::vector<std::string> out;
    for (uint32_t i : BuildOrder(s, sort, filter)) out.emplace_back(s.Name(s.entries[i]));
    return out;
}

using Names_t = std::vector<std::string>;

} // namespace

TEST(BuildOrder_NaturalNameSortDirectoriesFirst) {
    auto s = Make({{"file10.txt"}, {"File2.txt"}, {"zdir", true}, {"adir", true}, {"file1.txt"}});
    CHECK(Names(s) == (Names_t{"adir", "zdir", "file1.txt", "File2.txt", "file10.txt"}));
}

TEST(BuildOrder_LeadingZerosAndMixedCase) {
    auto s = Make({{"img010"}, {"IMG9"}, {"img0011"}});
    CHECK(Names(s) == (Names_t{"IMG9", "img010", "img0011"}));
}

TEST(BuildOrder_DescendingKeepsDirectoriesFirst) {
    auto s = Make({{"a.txt"}, {"b.txt"}, {"dir", true}});
    SortSpec sort;
    sort.descending = true;
    CHECK(Names(s, sort) == (Names_t{"dir", "b.txt", "a.txt"}));

    sort.directoriesFirst = false;
    CHECK(Names(s, sort) == (Names_t{"dir", "b.txt", "a.txt"}));   // "dir" > "b.txt" theo tên
}

TEST(BuildOrder_BySizeWithNameTieBreak) {
    auto s = Make({{"big", false, 300}, {"small", false, 10}, {"b-mid", false, 50}, {"a-mid", false, 50}});
    SortSpec sort;
    sort.column = SortColumn::Size;
    CHECK(Names(s, sort) == (Names_t{"small", "a-mid", "b-mid", "big"}));
}

TEST(BuildOrder_ByModified) {
    auto s = Make({{"new", false, 0, 300}, {"old", false, 0, 100}, {"mid", false, 0, 200}});
    SortSpec sort;
    sort.column = SortColumn::Modified;
    sort.descending = true;
    CHECK(Names(s, sort) == (Names_t{"new", "mid", "old"}));
}

TEST(BuildOrder_ByExtension) {
    auto s = Make({{"b.txt"}, {"a.zip"}, {"c.cpp"}, {".bashrc"}, {"README"}});
    SortSpec sort;
    sort.column = SortColumn::Extension;
    // Không phần mở rộng đứng đầu (".bashrc", "README" theo tên), rồi cpp, txt, zip.
    CHECK(Names(s, sort) == (Names_t{".bashrc", "README", "c.cpp", "b.txt", "a.zip"}));
}

TEST(BuildOrder_FilterHiddenAndText) {
    auto s = Make({{".git", true, 0, 0, EntryFlag_Hidden}, {"Report.PDF"}, {"notes.txt"}, {"report-old.pdf"}});
    // '-' (0x2D) < '.' (0x2E) nên "report-old.pdf" đứng trước "Report.PDF".
    CHECK(Names(s) == (Names_t{"notes.txt", "report-old.pdf", "Report.PDF"}));

    FilterSpec f;
    f.showHidden = true;
    CHECK(Names(s, {}, f).size() == 4);

    f.showHidden = false;
    f.text = "rePOrt";
    CHECK(Names(s, {}, f) == (Names_t{"report-old.pdf", "Report.PDF"}));
}

TEST(BuildOrder_UsesPlatformSortKeyWhenPresent) {
    // sortKey đảo ngược thứ tự chữ cái → kết quả phải theo key, không theo tên.
    auto s = Make({{"a"}, {"b"}, {"c"}});
    s.sortKeyArena = "321";
    for (uint32_t i = 0; i < 3; ++i) {
        s.entries[i].sortKeyOffset = i;
        s.entries[i].sortKeyLength = 1;
    }
    CHECK(Names(s) == (Names_t{"c", "b", "a"}));
}

TEST(BuildOrder_Empty) {
    DirectorySnapshot s;
    CHECK(BuildOrder(s, {}, {}).empty());
}
