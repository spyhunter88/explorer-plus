#include "AnimatedProgress.h"

#include <commctrl.h>

#include <algorithm>
#include <cmath>

namespace animated_progress {
namespace {

constexpr UINT_PTR kTimer = 1;
constexpr UINT kFrameMs = 16;              // ~60 hình/giây
constexpr double kGlowPeriod = 2.2;        // giây cho một lượt dải sáng
constexpr double kMarqueePeriod = 1.6;     // giây cho một lượt khối chạy (chưa biết tổng)

struct State {
    int       target = 0;      // 0..1000
    double    shown = 0;       // giá trị đang vẽ (trượt dần tới target)
    int       state = PBST_NORMAL;
    bool      marquee = false;
    ULONGLONG start = 0;       // gốc thời gian cho hiệu ứng
    ULONGLONG lastFrame = 0;
};

COLORREF Mix(COLORREF a, COLORREF b, double t) {
    auto ch = [&](int ca, int cb) { return static_cast<BYTE>(ca + (cb - ca) * t + 0.5); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)), ch(GetBValue(a), GetBValue(b)));
}

// Dải chuyển màu ngang a → b → a trong [left, right).
void Glow(HDC dc, int left, int right, int top, int bottom, COLORREF edge, COLORREF center) {
    if (right <= left) return;
    const int mid = (left + right) / 2;
    auto vertex = [](int x, int y, COLORREF c) {
        TRIVERTEX v{};
        v.x = x;
        v.y = y;
        v.Red = static_cast<COLOR16>(GetRValue(c) << 8);
        v.Green = static_cast<COLOR16>(GetGValue(c) << 8);
        v.Blue = static_cast<COLOR16>(GetBValue(c) << 8);
        return v;
    };
    TRIVERTEX v[4] = {vertex(left, top, edge), vertex(mid, bottom, center), vertex(mid, top, center),
                      vertex(right, bottom, edge)};
    GRADIENT_RECT r[2] = {{0, 1}, {2, 3}};
    GradientFill(dc, v, 4, r, 2, GRADIENT_FILL_RECT_H);
}

void Paint(HWND hwnd, State& s) {
    PAINTSTRUCT ps;
    HDC target = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int w = rc.right, h = rc.bottom;
    if (w <= 0 || h <= 0) {
        EndPaint(hwnd, &ps);
        return;
    }
    // Vẽ vào bitmap rồi chép một lần: không nháy.
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, w, h);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);

    const COLORREF track = RGB(230, 230, 230), border = RGB(188, 188, 188);
    const COLORREF fill = s.state == PBST_PAUSED  ? RGB(218, 165, 32)
                          : s.state == PBST_ERROR ? RGB(218, 38, 38)
                                                  : RGB(6, 176, 37);
    const COLORREF light = Mix(fill, RGB(255, 255, 255), 0.55);

    HBRUSH b = CreateSolidBrush(border);
    FrameRect(dc, &rc, b);
    DeleteObject(b);
    RECT inner{1, 1, w - 1, h - 1};
    b = CreateSolidBrush(track);
    FillRect(dc, &inner, b);
    DeleteObject(b);

    const int innerW = inner.right - inner.left;
    const double t = static_cast<double>(GetTickCount64() - s.start) / 1000.0;
    if (s.marquee) {
        // Chưa biết tổng: khối rộng 1/4 chạy từ trái qua phải, hai mép mờ dần.
        const int block = std::max(innerW / 4, 8);
        const double phase = std::fmod(t, kMarqueePeriod) / kMarqueePeriod;
        const int x = inner.left - block + static_cast<int>((innerW + block) * phase);
        const int l = std::max(x, static_cast<int>(inner.left)), r = std::min(x + block, static_cast<int>(inner.right));
        if (r > l) {
            SaveDC(dc);
            IntersectClipRect(dc, l, inner.top, r, inner.bottom);
            Glow(dc, x, x + block, inner.top, inner.bottom, Mix(track, fill, 0.35), fill);
            RestoreDC(dc, -1);
        }
    } else {
        const int fillRight = inner.left + static_cast<int>(innerW * std::clamp(s.shown, 0.0, 1000.0) / 1000.0 + 0.5);
        if (fillRight > inner.left) {
            RECT f{inner.left, inner.top, fillRight, inner.bottom};
            b = CreateSolidBrush(fill);
            FillRect(dc, &f, b);
            DeleteObject(b);
            // Dải sáng chạy dọc phần đã xong, cả khi phần trăm đứng yên. Dừng khi tạm dừng / lỗi.
            if (s.state == PBST_NORMAL) {
                const int fillW = fillRight - inner.left;
                const int band = std::clamp(innerW / 5, 24, 160);
                const double phase = std::fmod(t, kGlowPeriod) / kGlowPeriod;
                const int x = inner.left - band + static_cast<int>((fillW + band) * phase);
                SaveDC(dc);
                IntersectClipRect(dc, f.left, f.top, f.right, f.bottom);
                Glow(dc, x, x + band, inner.top, inner.bottom, fill, light);
                RestoreDC(dc, -1);
            }
        }
    }

    BitBlt(target, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* s = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE:
        s = new State;
        s->start = s->lastFrame = GetTickCount64();
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
        SetTimer(hwnd, kTimer, kFrameMs, nullptr);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kTimer);
        delete s;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    case WM_TIMER: {
        if (!s) return 0;
        const ULONGLONG now = GetTickCount64();
        const double dt = static_cast<double>(now - s->lastFrame) / 1000.0;
        s->lastFrame = now;
        // Trượt về giá trị mới (hằng số thời gian ~0,12 giây); lùi lại (job mới) thì nhảy ngay.
        if (s->target < s->shown) s->shown = s->target;
        else s->shown += (s->target - s->shown) * std::min(1.0, dt * 8.0);
        if (IsWindowVisible(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (s) Paint(hwnd, *s);
        else ValidateRect(hwnd, nullptr);
        return 0;
    case PBM_SETPOS:
        if (s) s->target = std::clamp(static_cast<int>(wp), 0, 1000);
        return 0;
    case PBM_SETSTATE:
        if (s) s->state = static_cast<int>(wp);
        return 0;
    case PBM_SETMARQUEE:
        if (s && s->marquee != (wp != 0)) {
            s->marquee = wp != 0;
            s->start = GetTickCount64();
            if (!s->marquee) s->shown = 0;
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace

void Register() {
    static bool done = false;
    if (done) return;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    done = RegisterClassExW(&wc) != 0;
}

} // namespace animated_progress
