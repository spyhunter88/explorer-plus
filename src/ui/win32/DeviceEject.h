#pragma once
// Gỡ an toàn thiết bị USB chứa một ổ đĩa ("Safely Remove Hardware" / Eject của Explorer với ổ USB).
#include <string>

// Yêu cầu Windows gỡ thiết bị USB chứa ổ `letter` (USB flash, ổ cứng / SSD ngoài): mọi volume trên thiết bị
// được dismount, sau đó rút ra an toàn. Không hiện hộp thoại nào của Windows.
// Ổ đang bị dùng (file mở, cửa sổ khác đang ở trong ổ...) → thử lại vài lần trong ~2 giây, vì handle theo dõi
// thư mục của chính app có thể chưa kịp đóng sau khi tab rời khỏi ổ.
// CHẶN (có thể vài giây): chỉ gọi từ luồng nền. false + `error` (câu thông báo cho người dùng) nếu thất bại.
bool EjectUsbDrive(wchar_t letter, std::wstring& error);
