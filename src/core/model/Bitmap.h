#pragma once
// Bitmap trên CPU do platform trả về (icon, thumbnail). UI tự upload lên GPU.

#include <cstdint>
#include <vector>

struct Bitmap {
    uint32_t width  = 0;
    uint32_t height = 0;
    uint32_t stride = 0;              // byte mỗi hàng
    std::vector<uint8_t> pixels;      // BGRA 8-bit, premultiplied alpha
};
