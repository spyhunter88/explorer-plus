// Điểm vào ứng dụng Windows. Xem docs/ARCHITECTURE.md §12.

#include <windows.h>

#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

#include <string>
#include <string_view>
#include <vector>

#include "Format.h"
#include "MainWindow.h"
#include "Win32SingleInstance.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int showCmd) {
    // Tham số dòng lệnh: các thư mục cần mở (đường dẫn tương đối → tuyệt đối).
    std::vector<std::wstring> args;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            // Shell (Win+E, menu chuột phải) có thể truyền tham số rỗng hoặc vị trí ảo
            // ("::{CLSID}", "shell:..."): không phải thư mục thật → bỏ qua, chỉ mở/kích hoạt cửa sổ.
            const std::wstring_view arg(argv[i]);
            if (arg.empty() || arg.starts_with(L"::") || arg.starts_with(L"shell:")) continue;
            wchar_t full[32768];
            const DWORD n = GetFullPathNameW(argv[i], 32768, full, nullptr);
            args.emplace_back(n > 0 && n < 32768 ? full : argv[i]);
        }
        LocalFree(argv);
    }

    // 1. Chỉ một instance: instance thứ hai chuyển đường dẫn sang instance đầu rồi thoát.
    SingleInstance single;
    if (!single.Acquire() && SingleInstance::ForwardToPrimary(MainWindow::kClassName, args)) return 0;

    // 2. COM STA + OLE (clipboard, menu Shell).
    if (FAILED(OleInitialize(nullptr))) return 1;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    int result = 0;
    {
        std::vector<Path> paths;
        for (const auto& a : args) paths.push_back(ParseUserPath(a));

        MainWindow window;
        if (!window.Create(showCmd, std::move(paths))) {
            result = 1;
        } else {
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            result = static_cast<int>(msg.wParam);
        }
    }
    OleUninitialize();
    return result;
}
