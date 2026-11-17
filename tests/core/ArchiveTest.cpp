// Kiểm tra core/Archive: nhận dạng file nén và tên thư mục giải nén.

#include "Archive.h"

#include "TestHarness.h"

TEST(Archive_RecognisesExtensions) {
    CHECK(IsArchiveName("photos.zip"));
    CHECK(IsArchiveName("PHOTOS.ZIP"));
    CHECK(IsArchiveName("driver.cab"));
    CHECK(IsArchiveName("src.tar.gz"));
    CHECK(IsArchiveName("src.tgz"));
    CHECK(IsArchiveName("backup.7z"));
    CHECK(IsArchiveName("film.rar"));
    CHECK(!IsArchiveName("notes.txt"));
    CHECK(!IsArchiveName("README"));
    CHECK(!IsArchiveName("disk.iso"));     // Windows gắn ổ ảo, không giải nén
    CHECK(!IsArchiveName(".zip"));         // dấu chấm ở đầu: không tính là đuôi
    CHECK(!IsArchiveName("zip"));
}

TEST(Archive_StemDropsCompressionExtensions) {
    CHECK(ArchiveStem("photos.zip") == "photos");
    CHECK(ArchiveStem("src.tar.gz") == "src");
    CHECK(ArchiveStem("src.tar.bz2") == "src");
    CHECK(ArchiveStem("src.tgz") == "src");
    CHECK(ArchiveStem("logs.gz") == "logs");
    CHECK(ArchiveStem("report.final.zip") == "report.final");
    CHECK(ArchiveStem("notes.txt") == "notes.txt");   // không phải file nén: nguyên tên
    CHECK(ArchiveStem("README") == "README");
}
