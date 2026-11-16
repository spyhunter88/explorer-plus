// Kiểm tra core/FileNames (tên người dùng gõ) và core/DropPolicy (hiệu ứng kéo-thả).

#include "DropPolicy.h"
#include "FileNames.h"

#include "TestHarness.h"
#include "fakes/FakeFileSystem.h"

// ----- Tên file -----

TEST(Names_TrimsLikeExplorer) {
    CHECK(CleanFileName("  report.txt  ", kWindowsNameRules).name == "report.txt");
    CHECK(CleanFileName("notes...", kWindowsNameRules).name == "notes");
    CHECK(CleanFileName("\xC2\xA0x\xE3\x80\x80", kWindowsNameRules).name == "x");   // U+00A0, U+3000
    CHECK(CleanFileName("a. . ", kWindowsNameRules).name == "a");
    CHECK(CleanFileName("Tài liệu", kWindowsNameRules).problem == NameProblem::None);
    CHECK(CleanFileName("dot.", kPosixNameRules).name == "dot.");   // POSIX giữ dấu chấm cuối
}

TEST(Names_Problems) {
    CHECK(CleanFileName("   ", kWindowsNameRules).problem == NameProblem::Empty);
    CHECK(CleanFileName("...", kWindowsNameRules).problem == NameProblem::Empty);
    CHECK(CleanFileName("a:b", kWindowsNameRules).problem == NameProblem::InvalidChar);
    CHECK(CleanFileName("a\tb", kWindowsNameRules).problem == NameProblem::InvalidChar);
    CHECK(CleanFileName("a:b", kPosixNameRules).problem == NameProblem::None);
    CHECK(CleanFileName("con", kWindowsNameRules).problem == NameProblem::Reserved);
    CHECK(CleanFileName("Com7.txt", kWindowsNameRules).problem == NameProblem::Reserved);
    CHECK(CleanFileName("lpt1", kWindowsNameRules).problem == NameProblem::Reserved);
    CHECK(CleanFileName("COM0", kWindowsNameRules).problem == NameProblem::None);
    CHECK(CleanFileName("console", kWindowsNameRules).problem == NameProblem::None);
    CHECK(CleanFileName("con", kPosixNameRules).problem == NameProblem::None);
}

TEST(Names_StemForRename) {
    CHECK(StemForRename("photo.final.jpg", false) == "photo.final");
    CHECK(StemForRename(".bashrc", false) == ".bashrc");
    CHECK(StemForRename("README", false) == "README");
    CHECK(StemForRename("folder.v2", true) == "folder.v2");
}

// ----- Kéo-thả -----

namespace {

constexpr uint8_t kAll = static_cast<uint8_t>(DropEffect::Copy) | static_cast<uint8_t>(DropEffect::Move) |
                         static_cast<uint8_t>(DropEffect::Link);

DropQuery Keys(bool ctrl = false, bool shift = false, bool alt = false, uint8_t allowed = kAll) {
    DropQuery q;
    q.ctrl = ctrl;
    q.shift = shift;
    q.alt = alt;
    q.allowed = allowed;
    return q;
}

std::vector<Path> Paths(std::initializer_list<const char*> list) {
    std::vector<Path> out;
    for (const char* p : list) out.emplace_back(p);
    return out;
}

} // namespace

TEST(Drop_DefaultSameDriveMovesOtherDriveCopies) {
    FakeFileSystem fs;
    fs.SetCaseInsensitive(true);
    CHECK(DecideDropEffect(Path("C:/dst"), Paths({"c:/src/a.txt"}), Keys(), fs) == DropEffect::Move);
    CHECK(DecideDropEffect(Path("D:/dst"), Paths({"C:/src/a.txt"}), Keys(), fs) == DropEffect::Copy);
    CHECK(DecideDropEffect(Path("//srv/share/x"), Paths({"//SRV/share/y/a"}), Keys(), fs) == DropEffect::Move);
}

TEST(Drop_ModifierKeys) {
    FakeFileSystem fs;
    CHECK(DecideDropEffect(Path("C:/dst"), Paths({"C:/src/a"}), Keys(true), fs) == DropEffect::Copy);
    CHECK(DecideDropEffect(Path("D:/dst"), Paths({"C:/src/a"}), Keys(false, true), fs) == DropEffect::Move);
    CHECK(DecideDropEffect(Path("C:/dst"), Paths({"C:/src/a"}), Keys(false, false, true), fs) == DropEffect::Copy);
}

TEST(Drop_Forbidden) {
    FakeFileSystem fs;
    fs.SetCaseInsensitive(true);
    CHECK(DecideDropEffect(Path("C:/src/sub"), Paths({"C:/SRC"}), Keys(), fs) == DropEffect::None);   // vào con
    CHECK(DecideDropEffect(Path("C:/src"), Paths({"C:/src"}), Keys(), fs) == DropEffect::None);       // vào chính nó
    CHECK(DecideDropEffect(Path("C:/src"), Paths({"C:/Src/a", "C:/src/b"}), Keys(), fs) == DropEffect::None);   // đã ở đó
    CHECK(DecideDropEffect(Path("C:/src"), Paths({"C:/src/a"}), Keys(true), fs) == DropEffect::Copy);   // Ctrl: bản sao
    CHECK(DecideDropEffect(Path("C:/x"), {}, Keys(), fs) == DropEffect::None);
}

TEST(Drop_FallsBackToAllowedEffect) {
    FakeFileSystem fs;
    const uint8_t copyOnly = static_cast<uint8_t>(DropEffect::Copy);
    const uint8_t moveOnly = static_cast<uint8_t>(DropEffect::Move);
    CHECK(DecideDropEffect(Path("C:/dst"), Paths({"C:/src/a"}), Keys(false, false, false, copyOnly), fs) == DropEffect::Copy);
    CHECK(DecideDropEffect(Path("D:/dst"), Paths({"C:/src/a"}), Keys(false, false, false, moveOnly), fs) == DropEffect::Move);
    CHECK(DecideDropEffect(Path("D:/dst"), Paths({"C:/src/a"}), Keys(false, false, false, 0), fs) == DropEffect::None);
}

TEST(Drop_PinnedNeverMoves) {
    FakeFileSystem fs;
    CHECK(DecideDropEffect(Path(), Paths({"C:/a"}), Keys(false, true), fs) == DropEffect::Link);
    const uint8_t copyMove = static_cast<uint8_t>(DropEffect::Copy) | static_cast<uint8_t>(DropEffect::Move);
    CHECK(DecideDropEffect(Path(), Paths({"C:/a"}), Keys(false, false, false, copyMove), fs) == DropEffect::Copy);
}
