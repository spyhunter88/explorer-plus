#include "WinEAgent.h"

#include <windows.h>

namespace wine_agent {
namespace {

constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValue = L"ExplorerPlus.WinE";
constexpr const wchar_t* kWindowClass = L"ExplorerPlus.WinEAgent";
constexpr const wchar_t* kMutexName = L"Local\\ExplorerPlus.WinEAgent";
constexpr UINT kLaunchMessage = WM_APP + 1;
// Phím ảo chưa gán (AutoHotkey cũng dùng): gửi trước khi nhả phím Windows để Start menu không bật lên.
constexpr WORD kMaskKey = 0xE8;

HWND g_window = nullptr;
bool g_swallowing = false;   // đang nuốt phím E (từ lúc nhấn tới lúc nhả)

std::wstring RunCommand() {
    return L"\"" + ThisExe() + L"\" " + kArgument;
}

std::wstring ReadRunValue() {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS)
        return {};
    std::wstring s(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, s.data(), &bytes) != ERROR_SUCCESS)
        return {};
    s.resize(wcsnlen(s.c_str(), s.size()));
    return s;
}

bool Launch(const std::wstring& args) {
    std::wstring cmd = L"\"" + ThisExe() + L"\"";
    if (!args.empty()) cmd += L" " + args;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void StopRunningAgent() {
    if (HWND w = FindWindowExW(HWND_MESSAGE, nullptr, kWindowClass, nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        PostMessageW(w, WM_CLOSE, 0, 0);
        if (process) {   // chờ agent cũ thoát (và nhả mutex) trước khi chạy agent mới
            WaitForSingleObject(process, 2000);
            CloseHandle(process);
        }
    }
}

void SendMaskKey() {
    INPUT in[2]{};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = kMaskKey;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

LRESULT CALLBACK KeyboardHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        // Không bỏ qua phím injected: bàn phím ảo, Remote Desktop cũng gửi Win+E theo cách đó.
        // Phím mặt nạ của chính agent (kMaskKey) không phải Win/E nên đi qua bình thường.
        {
            if (k->vkCode == 'E') {
                if (!down && g_swallowing) {   // nhả E (kể cả khi đã nhả Windows trước)
                    g_swallowing = false;
                    return 1;
                }
                // Đọc trạng thái phím Windows từ hệ thống thay vì tự theo dõi bằng cờ: hook có thể lỡ sự kiện
                // nhả phím (Win+L / màn hình khoá, UAC, đăng nhập lại, hook bị bỏ qua vì quá LowLevelHooksTimeout)
                // khiến cờ kẹt ở "đang giữ" và mọi lần gõ E đều mở app.
                const bool winHeld = GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0;
                const bool otherModifiers = GetAsyncKeyState(VK_CONTROL) < 0 || GetAsyncKeyState(VK_SHIFT) < 0 ||
                                            GetAsyncKeyState(VK_MENU) < 0;
                if (down && !winHeld) g_swallowing = false;   // lỡ sự kiện nhả E trước đó: đừng nuốt lần nhả sau
                if (down && winHeld && !otherModifiers) {
                    if (!g_swallowing) {   // lặp phím khi giữ: không mở thêm cửa sổ
                        g_swallowing = true;
                        SendMaskKey();
                        PostMessageW(g_window, kLaunchMessage, 0, 0);
                    }
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK AgentProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case kLaunchMessage:
        // Không tự gửi tab sang cửa sổ đang mở ở đây: SendMessageTimeout có thể chờ vài giây, trong khi luồng này
        // còn chạy hook bàn phím của cả hệ thống. Tiến trình con lo việc đó (WinMain).
        AllowSetForegroundWindow(ASFW_ANY);   // để tiến trình con đưa được cửa sổ nhận tab lên trước
        Launch(kLaunchArgument);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace

std::wstring ThisExe() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) {
            path.resize(n);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

int Run() {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {   // đã có agent khác
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = AgentProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);
    g_window = CreateWindowExW(0, kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    HHOOK hook = g_window ? SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, wc.hInstance, 0) : nullptr;

    int result = 1;
    if (hook) {
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        result = 0;
        UnhookWindowsHookEx(hook);
    }
    if (g_window) DestroyWindow(g_window);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return result;
}

bool IsRegistered() {
    const std::wstring value = ReadRunValue();
    const std::wstring want = RunCommand();
    return !value.empty() && CompareStringOrdinal(value.c_str(), static_cast<int>(value.size()), want.c_str(),
                                                  static_cast<int>(want.size()), TRUE) == CSTR_EQUAL;
}

bool SetRegistered(bool enable, std::wstring& error) {
    StopRunningAgent();
    if (enable) {
        const std::wstring cmd = RunCommand();
        const LSTATUS r = RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, cmd.c_str(),
                                          static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
        if (r != ERROR_SUCCESS) {
            error = L"Couldn't register the Win+E helper to start at sign-in, error " + std::to_wstring(r) + L".";
            return false;
        }
        if (!Launch(kArgument)) {
            error = L"Couldn't start the Win+E helper, error " + std::to_wstring(GetLastError()) + L".";
            return false;
        }
    } else {
        const LSTATUS r = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
        if (r != ERROR_SUCCESS && r != ERROR_FILE_NOT_FOUND) {
            error = L"Couldn't remove the Win+E helper from start-up, error " + std::to_wstring(r) + L".";
            return false;
        }
    }
    return true;
}

void EnsureRunning() {
    if (!IsRegistered() || FindWindowExW(HWND_MESSAGE, nullptr, kWindowClass, nullptr)) return;
    Launch(kArgument);
}

bool RemoveLegacyRegistration() {
    constexpr const wchar_t* kLegacyRunValue = L"DualFileManager.WinE";
    constexpr const wchar_t* kLegacyWindowClass = L"DualNativeFileManager.WinEAgent";
    const bool registered =
        RegGetValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRunValue, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) ==
        ERROR_SUCCESS;
    if (registered) RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kLegacyRunValue);
    if (HWND w = FindWindowExW(HWND_MESSAGE, nullptr, kLegacyWindowClass, nullptr)) {   // agent cũ còn giữ hook
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        PostMessageW(w, WM_CLOSE, 0, 0);
        if (process) {
            WaitForSingleObject(process, 2000);
            CloseHandle(process);
        }
    }
    return registered;
}

} // namespace wine_agent
