// Điểm vào ứng dụng Windows. Xem docs/ARCHITECTURE.md §12.

#include <windows.h>

#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

#include <cwchar>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Format.h"
#include "JumpList.h"
#include "MainWindow.h"
#include "SettingsDialog.h"
#include "WinEAgent.h"
#include "WindowHandoff.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int showCmd) {
    // Tiến trình nền bắt Win+E (không có cửa sổ). Xem WinEAgent.h.
    if (wcsstr(GetCommandLineW(), wine_agent::kArgument)) return wine_agent::Run();
    // Bộ gỡ cài đặt gọi: xoá tích hợp Windows và jump list rồi thoát (không mở cửa sổ).
    if (wcsstr(GetCommandLineW(), L"--unregister")) {
        if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            RemoveShellIntegration();
            ClearJumpList();
            CoUninitialize();
        }
        return 0;
    }

    // Tham số dòng lệnh: các thư mục cần mở (đường dẫn tương đối → tuyệt đối).
    std::vector<std::wstring> args;
    bool freshWindow = false;          // --new-window: cửa sổ tách ra từ tab (không mở lại tab của phiên)
    bool fromWinE = false;             // --win-e: Win+E (WinEAgent.h)
    std::optional<RECT> placeAt;       // --rect=l,t,r,b
    std::optional<uint64_t> workspace; // --workspace=<id>: mở các tab của workspace (sidebar, jump list)
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            // Shell (Win+E, menu chuột phải) có thể truyền tham số rỗng hoặc vị trí ảo
            // ("::{CLSID}", "shell:..."): không phải thư mục thật → bỏ qua, chỉ mở/kích hoạt cửa sổ.
            const std::wstring_view arg(argv[i]);
            if (arg == L"--new-window") {
                freshWindow = true;
                continue;
            }
            if (arg == wine_agent::kLaunchArgument) {
                fromWinE = true;
                continue;
            }
            if (arg.starts_with(L"--workspace=")) {
                const uint64_t id = wcstoull(argv[i] + 12, nullptr, 10);
                if (id != 0) workspace = id;
                continue;
            }
            if (arg.starts_with(L"--rect=")) {
                RECT r{};
                if (swscanf_s(argv[i] + 7, L"%ld,%ld,%ld,%ld", &r.left, &r.top, &r.right, &r.bottom) == 4 &&
                    r.right > r.left && r.bottom > r.top)
                    placeAt = r;
                continue;
            }
            // Ngoại lệ: This PC có trang riêng trong app.
            if (_wcsicmp(argv[i], L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}") == 0 ||
                _wcsicmp(argv[i], L"shell:MyComputerFolder") == 0) {
                args.emplace_back(L"This PC");
                continue;
            }
            if (arg.empty() || arg.starts_with(L"::") || arg.starts_with(L"shell:")) continue;
            wchar_t full[32768];
            const DWORD n = GetFullPathNameW(argv[i], 32768, full, nullptr);
            args.emplace_back(n > 0 && n < 32768 ? full : argv[i]);
        }
        LocalFree(argv);
    }

    // Mỗi lần mở app là một instance riêng; kéo-thả giữa các instance đi qua OLE (CF_HDROP) như với Explorer.
    MigrateLegacyInstall();   // bản cũ tên "Dual File Manager": dữ liệu + registry → tên ExplorerPlus
    wine_agent::EnsureRunning();

    // Mở thư mục từ ngoài app (desktop, Explorer, app khác, jump list): đã có cửa sổ thì thêm tab vào cửa sổ dùng
    // gần nhất. Win+E cũng vậy, với tab This PC (như Explorer có tab). Mở app không kèm thư mục (Start, taskbar),
    // tách tab, workspace vẫn mở cửa sổ mới. Xem WindowHandoff.h.
    if (fromWinE && args.empty()) {
        if (!freshWindow && !workspace && !placeAt &&
            window_handoff::SendToRunningWindow(MainWindow::kClassName, {L"This PC"}))
            return 0;
        // Chưa có cửa sổ: mở như mở app (khôi phục tab của phiên trước).
    } else if (!args.empty() && !freshWindow && !workspace && !placeAt &&
               window_handoff::SendToRunningWindow(MainWindow::kClassName, args)) {
        return 0;
    }

    // COM STA + OLE (clipboard, menu Shell).
    if (FAILED(OleInitialize(nullptr))) return 1;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    int result = 0;
    {
        std::vector<Path> paths;
        for (const auto& a : args) paths.push_back(ParseUserPath(a));

        MainWindow window;
        if (!window.Create(showCmd, std::move(paths), freshWindow, placeAt, workspace)) {
            result = 1;
        } else {
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (SearchWindow::PreTranslate(msg)) continue;   // Tab / Enter / Esc trong cửa sổ tìm kiếm
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            result = static_cast<int>(msg.wParam);
        }
    }
    OleUninitialize();
    return result;
}
