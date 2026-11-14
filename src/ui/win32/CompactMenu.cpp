#include "CompactMenu.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>

namespace {

constexpr const wchar_t* kClassName = L"DualNativeFileManager.CompactMenu";
constexpr float kPad = 4;
constexpr float kIconBtnW = 40, kIconBtnH = 36, kIconGap = 2;
constexpr float kItemH = 32;
constexpr float kSepH = 9;
constexpr float kMinWidth = 232;

D2D1_COLOR_F MenuBackground(const Theme& t) { return t.dark ? Rgb(0x2C2C2C) : Rgb(0xF9F9F9); }
D2D1_COLOR_F MenuHover(const Theme& t) { return t.dark ? Rgb(0xFFFFFF, 0.08f) : Rgb(0x000000, 0.06f); }
D2D1_COLOR_F MenuSeparator(const Theme& t) { return t.dark ? Rgb(0x3F3F3F) : Rgb(0xE5E5E5); }
D2D1_COLOR_F Disabled(const Theme& t) { return t.dark ? Rgb(0xFFFFFF, 0.3f) : Rgb(0x000000, 0.3f); }

bool Contains(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

} // namespace

CompactMenu::~CompactMenu() {
    if (tooltip_) DestroyWindow(tooltip_);
    if (hwnd_) DestroyWindow(hwnd_);
}

bool CompactMenu::EnsureWindow() {
    if (hwnd_) return true;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = StaticProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);   // lần thứ hai trả lỗi "đã đăng ký": không sao
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kClassName, L"", WS_POPUP, 0, 0, 10,
                            10, owner_, nullptr, instance, this);
    if (!hwnd_) return false;
    const DWORD round = 2;   // DWMWA_WINDOW_CORNER_PREFERENCE = DWMWCP_ROUND (Windows 11; Windows 10 bỏ qua)
    DwmSetWindowAttribute(hwnd_, 33, &round, sizeof(round));
    rendererReady_ = renderer_.Initialize(hwnd_, static_cast<float>(dpi_));

    tooltip_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, TOOLTIPS_CLASSW, nullptr,
                               WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, 0, 0, 0, 0, hwnd_, nullptr, instance, nullptr);
    if (tooltip_) {
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        ti.hwnd = hwnd_;
        ti.uId = 1;
        ti.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }
    return true;
}

LRESULT CALLBACK CompactMenu::StaticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<CompactMenu*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<CompactMenu*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return self && self->hwnd_ == hwnd ? self->Proc(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

void CompactMenu::Layout() {
    slots_.clear();
    float w = kMinWidth;
    float y = kPad;
    if (!iconRow_.empty()) {
        float x = kPad;
        for (size_t i = 0; i < iconRow_.size(); ++i) {
            slots_.push_back({true, i, D2D1::RectF(x, y, x + kIconBtnW, y + kIconBtnH)});
            x += kIconBtnW + kIconGap;
        }
        w = std::max(w, x - kIconGap + kPad);
        y += kIconBtnH + kSepH / 2;
        iconRowBottom_ = y;   // vạch ngăn dưới hàng icon
        y += kSepH / 2;
    } else {
        iconRowBottom_ = 0;
    }
    for (size_t i = 0; i < items_.size(); ++i) {
        const CompactMenuItem& it = items_[i];
        if (it.separatorBefore && i > 0) y += kSepH;
        float need = 44 + renderer_.MeasureText(it.text, it.bold ? TextStyle::Bold : TextStyle::Normal) + 20;
        if (!it.shortcut.empty()) need += 32 + renderer_.MeasureText(it.shortcut, TextStyle::Normal);
        w = std::max(w, need + 2 * kPad);
        slots_.push_back({false, i, D2D1::RectF(kPad, y, 0, y + kItemH)});
        y += kItemH;
    }
    w = std::min(w, 480.0f);
    for (Slot& s : slots_)
        if (!s.icon) s.rect.right = w - kPad;
    width_ = w;
    height_ = y + kPad;
}

void CompactMenu::Paint() {
    if (!rendererReady_ || !renderer_.BeginFrame(MenuBackground(theme_))) return;
    const D2D1_COLOR_F hover = MenuHover(theme_), dim = Disabled(theme_);
    for (size_t s = 0; s < slots_.size(); ++s) {
        const Slot& slot = slots_[s];
        const CompactMenuItem& it = slot.icon ? iconRow_[slot.index] : items_[slot.index];
        const D2D1_RECT_F& r = slot.rect;
        if (static_cast<int>(s) == hot_ && it.enabled) renderer_.FillRounded(r, 4, hover);
        const D2D1_COLOR_F color = it.enabled ? theme_.text : dim;
        if (slot.icon) {
            if (it.glyph) renderer_.Text(it.glyph, r, color, TextStyle::IconLarge);
            continue;
        }
        if (it.separatorBefore && slot.index > 0) {
            const float ly = r.top - kSepH / 2;
            renderer_.Line({0, ly}, {width_, ly}, MenuSeparator(theme_));
        }
        if (it.glyph) renderer_.Text(it.glyph, D2D1::RectF(r.left + 6, r.top, r.left + 34, r.bottom), color, TextStyle::IconLarge);
        float textRight = r.right - 12;
        if (!it.shortcut.empty()) {
            renderer_.Text(it.shortcut, D2D1::RectF(r.left + 44, r.top, r.right - 12, r.bottom),
                           it.enabled ? theme_.textDim : dim, TextStyle::Right);
            textRight -= renderer_.MeasureText(it.shortcut, TextStyle::Normal) + 24;
        }
        renderer_.Text(it.text, D2D1::RectF(r.left + 44, r.top, textRight, r.bottom), color,
                       it.bold ? TextStyle::Bold : TextStyle::Normal);
    }
    if (iconRowBottom_ > 0) renderer_.Line({0, iconRowBottom_}, {width_, iconRowBottom_}, MenuSeparator(theme_));
    renderer_.EndFrame();
}

int CompactMenu::SlotAt(float x, float y) const {
    for (size_t i = 0; i < slots_.size(); ++i)
        if (Contains(slots_[i].rect, x, y)) return static_cast<int>(i);
    return -1;
}

void CompactMenu::SetHot(int slot, bool fromKeyboard) {
    (void)fromKeyboard;
    if (slot == hot_) return;
    hot_ = slot;
    UpdateTooltip();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Tooltip cho nút ở hàng icon (giống Explorer): hiện ngay dưới nút.
void CompactMenu::UpdateTooltip() {
    if (!tooltip_) return;
    TTTOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.hwnd = hwnd_;
    ti.uId = 1;
    const bool show = hot_ >= 0 && slots_[static_cast<size_t>(hot_)].icon;
    if (!show) {
        SendMessageW(tooltip_, TTM_TRACKACTIVATE, FALSE, reinterpret_cast<LPARAM>(&ti));
        return;
    }
    const Slot& s = slots_[static_cast<size_t>(hot_)];
    tooltipText_ = iconRow_[s.index].text;
    ti.lpszText = tooltipText_.data();
    SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    POINT pt{static_cast<LONG>(s.rect.left * Scale()), static_cast<LONG>((s.rect.bottom + 6) * Scale())};
    ClientToScreen(hwnd_, &pt);
    SendMessageW(tooltip_, TTM_TRACKPOSITION, 0, MAKELPARAM(pt.x, pt.y));
    SendMessageW(tooltip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&ti));
}

// Phím mũi tên: lên/xuống qua các lệnh (hàng icon tính là một dòng), trái/phải trong hàng icon.
void CompactMenu::MoveHot(int delta, bool horizontal) {
    std::vector<int> icons, rows;
    for (size_t i = 0; i < slots_.size(); ++i) {
        const Slot& s = slots_[i];
        const bool enabled = s.icon ? iconRow_[s.index].enabled : items_[s.index].enabled;
        if (!enabled) continue;
        (s.icon ? icons : rows).push_back(static_cast<int>(i));
    }
    const bool onIcon = hot_ >= 0 && slots_[static_cast<size_t>(hot_)].icon;
    if (horizontal) {
        if (icons.empty()) return;
        if (!onIcon) {
            if (hot_ < 0) SetHot(icons.front(), true);
            return;
        }
        auto it = std::find(icons.begin(), icons.end(), hot_);
        const long pos = (static_cast<long>(it - icons.begin()) + delta + static_cast<long>(icons.size())) %
                         static_cast<long>(icons.size());
        SetHot(icons[static_cast<size_t>(pos)], true);
        return;
    }
    // Dọc: dãy "dòng" = [hàng icon (nếu có)] + các lệnh.
    std::vector<int> lines;
    if (!icons.empty()) lines.push_back(onIcon ? hot_ : icons.front());
    lines.insert(lines.end(), rows.begin(), rows.end());
    if (lines.empty()) return;
    if (hot_ < 0) {
        SetHot(delta > 0 ? (rows.empty() ? lines.front() : rows.front()) : lines.back(), true);
        return;
    }
    auto it = std::find(lines.begin(), lines.end(), hot_);
    const long cur = it == lines.end() ? 0 : static_cast<long>(it - lines.begin());
    const long n = static_cast<long>(lines.size());
    SetHot(lines[static_cast<size_t>((cur + delta + n) % n)], true);
}

void CompactMenu::Activate(int slot) {
    if (slot < 0 || static_cast<size_t>(slot) >= slots_.size()) return;
    const Slot& s = slots_[static_cast<size_t>(slot)];
    const CompactMenuItem& it = s.icon ? iconRow_[s.index] : items_[s.index];
    if (!it.enabled) return;
    result_ = it.id;
    done_ = true;
}

LRESULT CompactMenu::Proc(UINT msg, WPARAM wp, LPARAM lp) {
    const float x = static_cast<float>(GET_X_LPARAM(lp)) / Scale();
    const float y = static_cast<float>(GET_Y_LPARAM(lp)) / Scale();
    const bool inside = x >= 0 && y >= 0 && x < width_ && y < height_;
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        Paint();
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE:
        SetHot(inside ? SlotAt(x, y) : -1, false);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
        if (!inside) done_ = true;   // bấm ra ngoài: đóng menu (lần bấm này bị nuốt, giống menu Win32)
        else pressed_ = true;
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        if (inside) Activate(SlotAt(x, y));
        pressed_ = false;
        return 0;
    case WM_CAPTURECHANGED:
        if (reinterpret_cast<HWND>(lp) != hwnd_) done_ = true;   // Alt+Tab, cửa sổ khác lấy chuột
        return 0;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

UINT CompactMenu::Show(HWND owner, POINT screen, const std::vector<CompactMenuItem>& iconRow,
                       const std::vector<CompactMenuItem>& items, const Theme& theme, UINT dpi, UINT moreId) {
    if (hwnd_ && owner_ != owner) {   // cửa sổ popup thuộc về một cửa sổ chủ cố định
        if (tooltip_) DestroyWindow(tooltip_);
        DestroyWindow(hwnd_);
        hwnd_ = tooltip_ = nullptr;
        renderer_ = D2DRenderer{};
    }
    owner_ = owner;
    dpi_ = dpi;
    if (!EnsureWindow() || !rendererReady_) return 0;
    theme_ = theme;
    iconRow_ = iconRow;
    items_ = items;
    moreId_ = moreId;
    hot_ = -1;
    done_ = false;
    pressed_ = false;
    result_ = 0;
    renderer_.SetDpi(static_cast<float>(dpi));
    const BOOL dark = theme.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE: viền DWM theo chế độ tối */, &dark, sizeof(dark));
    Layout();

    // Vị trí giống TrackPopupMenu: góc trên-trái tại con trỏ, lật sang trái / lên trên nếu tràn màn hình.
    const int w = static_cast<int>(width_ * Scale() + 0.5f), h = static_cast<int>(height_ * Scale() + 0.5f);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& work = mi.rcWork;
    int px = screen.x, py = screen.y;
    if (px + w > work.right) px = std::max<int>(work.left, screen.x - w);
    if (py + h > work.bottom) py = std::max<int>(work.top, screen.y - h);
    SetWindowPos(hwnd_, HWND_TOPMOST, px, py, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    renderer_.Resize(static_cast<UINT>(w), static_cast<UINT>(h));
    Paint();
    SetCapture(hwnd_);

    // Vòng lặp modal: phím đi tới cửa sổ đang có focus (cửa sổ chính) nên đọc ngay tại đây.
    MSG msg;
    while (!done_) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) {
            if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
            const bool shift = GetKeyState(VK_SHIFT) < 0;
            switch (msg.wParam) {
            case VK_ESCAPE:
            case VK_MENU:
                done_ = true;
                break;
            case VK_F10:
                if (shift && moreId_) result_ = moreId_;
                done_ = true;
                break;
            case VK_APPS:
                if (moreId_) result_ = moreId_;
                done_ = true;
                break;
            case VK_UP: MoveHot(-1, false); break;
            case VK_DOWN:
            case VK_TAB: MoveHot(shift && msg.wParam == VK_TAB ? -1 : 1, false); break;
            case VK_LEFT: MoveHot(-1, true); break;
            case VK_RIGHT: MoveHot(1, true); break;
            case VK_RETURN:
            case VK_SPACE: Activate(hot_); break;
            default: break;
            }
            continue;
        }
        if (msg.message == WM_CHAR || msg.message == WM_SYSCHAR || msg.message == WM_KEYUP ||
            msg.message == WM_SYSKEYUP)
            continue;
        if (msg.message == WM_NCLBUTTONDOWN || msg.message == WM_NCRBUTTONDOWN) {
            done_ = true;
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (!done_ && GetCapture() != hwnd_) done_ = true;
    }

    if (GetCapture() == hwnd_) ReleaseCapture();
    hot_ = -1;
    UpdateTooltip();
    ShowWindow(hwnd_, SW_HIDE);
    return result_;
}
