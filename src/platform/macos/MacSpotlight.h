#pragma once
// Truy vấn Spotlight đồng bộ (MDQuery, CoreServices) — chặn, chỉ gọi từ luồng nền.
// Dùng cho thư mục ảo "mac:tag:<tên>" và mục "Gần đây".
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "model/Path.h"
#include "util/CancellationToken.h"

namespace macos {

struct SpotlightHit {
    Path   path;
    double lastUsed = 0;   // giây từ 2001-01-01 (CFAbsoluteTime); 0 nếu không có
};

// `query`: cú pháp MDQuery, ví dụ `kMDItemUserTags == "Red"`. home = true: chỉ trong thư mục người dùng,
// false: cả máy. Trả tối đa maxCount kết quả (thứ tự bất kỳ).
std::vector<SpotlightHit> SpotlightQuery(const std::string& query, bool home, size_t maxCount,
                                         const CancellationToken& cancel);
// Như trên nhưng chỉ trong các thư mục `scopes` (kể cả thư mục con).
std::vector<SpotlightHit> SpotlightQueryIn(const std::string& query, const std::vector<Path>& scopes, size_t maxCount,
                                           const CancellationToken& cancel);

// Chuỗi đặt trong dấu "" của MDQuery: escape '\' và '"'.
std::string SpotlightQuote(std::string_view text);

} // namespace macos
