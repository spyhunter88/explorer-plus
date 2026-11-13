#pragma once
// Bảng màu sáng/tối, theo cài đặt của Windows.

#include <windows.h>

#include <d2d1.h>

#include <cstdint>

struct Theme {
    bool dark = false;
    D2D1_COLOR_F background;
    D2D1_COLOR_F pane;
    D2D1_COLOR_F chrome;          // thanh tab, header cột, status
    D2D1_COLOR_F tabActive;
    D2D1_COLOR_F hover;
    D2D1_COLOR_F text;
    D2D1_COLOR_F textDim;
    D2D1_COLOR_F textOnAccent;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F selection;         // panel đang hoạt động
    D2D1_COLOR_F selectionInactive;
    D2D1_COLOR_F border;
    D2D1_COLOR_F banner;
    D2D1_COLOR_F bannerText;
    D2D1_COLOR_F error;
    D2D1_COLOR_F button;
    D2D1_COLOR_F progressTrack;
    D2D1_COLOR_F scrollThumb;
};

inline D2D1_COLOR_F Rgb(uint32_t rgb, float alpha = 1.0f) {
    return D2D1::ColorF(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
                        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                        static_cast<float>(rgb & 0xFF) / 255.0f, alpha);
}

inline Theme MakeTheme(bool dark) {
    Theme t;
    t.dark = dark;
    if (dark) {
        t.background = Rgb(0x1E1E1E);
        t.pane = Rgb(0x202020);
        t.chrome = Rgb(0x2B2B2B);
        t.tabActive = Rgb(0x202020);
        t.hover = Rgb(0xFFFFFF, 0.07f);
        t.text = Rgb(0xE6E6E6);
        t.textDim = Rgb(0x9A9A9A);
        t.textOnAccent = Rgb(0xFFFFFF);
        t.accent = Rgb(0x4C9AFF);
        t.selection = Rgb(0x2F5D9A);
        t.selectionInactive = Rgb(0x3A3A3A);
        t.border = Rgb(0x3A3A3A);
        t.banner = Rgb(0x4A3A12);
        t.bannerText = Rgb(0xF5DFA8);
        t.error = Rgb(0xFF8A80);
        t.button = Rgb(0x3C3C3C);
        t.progressTrack = Rgb(0x3A3A3A);
        t.scrollThumb = Rgb(0x5A5A5A);
    } else {
        t.background = Rgb(0xF3F3F3);
        t.pane = Rgb(0xFFFFFF);
        t.chrome = Rgb(0xF0F0F0);
        t.tabActive = Rgb(0xFFFFFF);
        t.hover = Rgb(0x000000, 0.05f);
        t.text = Rgb(0x1B1B1B);
        t.textDim = Rgb(0x6E6E6E);
        t.textOnAccent = Rgb(0xFFFFFF);
        t.accent = Rgb(0x0A64D6);
        t.selection = Rgb(0xCCE4FF);
        t.selectionInactive = Rgb(0xE5E5E5);
        t.border = Rgb(0xDDDDDD);
        t.banner = Rgb(0xFFF4CE);
        t.bannerText = Rgb(0x5C4400);
        t.error = Rgb(0xC42B1C);
        t.button = Rgb(0xE6E6E6);
        t.progressTrack = Rgb(0xE0E0E0);
        t.scrollThumb = Rgb(0xC2C2C2);
    }
    return t;
}

// HKCU\...\Themes\Personalize\AppsUseLightTheme = 0 → chế độ tối.
inline bool SystemPrefersDark() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return false;
    return value == 0;
}
