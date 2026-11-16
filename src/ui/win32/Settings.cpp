#include "Settings.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "win32/Win32Util.h"

const UINT kSettingsChangedMessage = RegisterWindowMessageW(L"ExplorerPlus.SettingsChanged");

// Định dạng (mỗi dòng một khoá; khoá lặp lại = danh sách):
//   confirmTrash=1
//   fileDialogs=app | windows
//   menuStyle=compact | classic
//   menuItems=4294967295      (bitmask kMenu*)
//   recentIgnore=C:/Temp      recentIgnoreTypes=.tmp; .log      recentShow=0      recentCount=7
//   workspaces=1              workspaceMaxTabs=20
//   jumpList=11               jumpShortcut=D:/a
//   pin=D:/Dự án              recentHide=C:/x.txt
bool SharedSettings::ParseKey(std::string_view key, const std::string& value) {
    if (key == "confirmTrash") {
        confirmTrash = value != "0";
    } else if (key == "fileDialogs") {
        windowsFileDialogs = value == "windows";
    } else if (key == "menuStyle") {
        compactMenu = value != "classic";
    } else if (key == "menuItems") {
        if (!value.empty()) contextMenuItems = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
    } else if (key == "recentIgnore") {
        if (!value.empty()) recentIgnorePaths.push_back(value);
    } else if (key == "recentIgnoreTypes") {
        recentIgnoreTypes = value;
    } else if (key == "recentHideFolders") {   // khoá cũ: "không hiện thư mục" = chỉ file
        if (value == "1") recentShow = 1;
    } else if (key == "recentShow") {
        const int v = std::atoi(value.c_str());
        if (v >= 0 && v <= 2) recentShow = v;
    } else if (key == "recentCount") {
        const int v = std::atoi(value.c_str());
        if (v >= 1) recentCount = std::min(v, 20);
    } else if (key == "workspaces") {
        workspacesEnabled = value != "0";
    } else if (key == "workspaceMaxTabs") {
        const int v = std::atoi(value.c_str());
        if (v >= 1) workspaceMaxTabs = std::min(v, 50);
    } else if (key == "jumpList") {
        if (!value.empty()) jumpListSources = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
    } else if (key == "jumpShortcut") {
        if (!value.empty()) jumpShortcuts.emplace_back(value);
    } else if (key == "pin") {
        if (!value.empty()) pinned.emplace_back(value);
    } else if (key == "recentHide") {
        if (!value.empty()) recentHidden.emplace_back(value);
    } else {
        return false;
    }
    return true;
}

std::string SerializeSharedSettings(const SharedSettings& s) {
    std::ostringstream out;
    out << "confirmTrash=" << (s.confirmTrash ? "1" : "0") << "\n";
    out << "fileDialogs=" << (s.windowsFileDialogs ? "windows" : "app") << "\n";
    out << "menuStyle=" << (s.compactMenu ? "compact" : "classic") << "\n";
    out << "menuItems=" << s.contextMenuItems << "\n";
    for (const Utf8& p : s.recentIgnorePaths) out << "recentIgnore=" << p << "\n";
    out << "recentIgnoreTypes=" << s.recentIgnoreTypes << "\n";
    out << "recentShow=" << s.recentShow << "\n";
    out << "recentCount=" << s.recentCount << "\n";
    out << "workspaces=" << (s.workspacesEnabled ? "1" : "0") << "\n";
    out << "workspaceMaxTabs=" << s.workspaceMaxTabs << "\n";
    out << "jumpList=" << s.jumpListSources << "\n";
    for (const Path& p : s.jumpShortcuts) out << "jumpShortcut=" << p.Str() << "\n";
    for (const Path& p : s.pinned) out << "pin=" << p.Str() << "\n";
    for (const Path& p : s.recentHidden) out << "recentHide=" << p.Str() << "\n";
    return out.str();
}

SharedSettings ParseSharedSettings(std::string_view text) {
    SharedSettings s;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        s.ParseKey(line.substr(0, eq), std::string(line.substr(eq + 1)));
    }
    return s;
}

bool ReadSharedSettings(const Path& file, SharedSettings& out) {
    std::ifstream in(win32::ToNativePath(file), std::ios::binary);
    if (!in) return false;
    std::ostringstream text;
    text << in.rdbuf();
    out = ParseSharedSettings(text.str());
    return true;
}

void WriteSharedSettings(const Path& file, const SharedSettings& s) {
    // Ghi file tạm rồi thay thế: không bao giờ để lại file ghi dở.
    const std::wstring target = win32::ToNativePath(file);
    const std::wstring temp = target + L".tmp";
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f << SerializeSharedSettings(s);
    }
    MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
}

SharedSettings UpdateSharedSettings(const Path& file, const SharedSettings& fallback,
                                    const std::function<void(SharedSettings&)>& edit) {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\ExplorerPlus.Settings");
    // Chờ có hạn: một tiến trình treo khi đang giữ khoá không được chặn mọi cửa sổ khác mãi mãi.
    const DWORD wait = mutex ? WaitForSingleObject(mutex, 2000) : WAIT_FAILED;
    const bool locked = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;

    SharedSettings s = fallback;
    ReadSharedSettings(file, s);
    edit(s);
    WriteSharedSettings(file, s);

    if (locked) ReleaseMutex(mutex);
    if (mutex) CloseHandle(mutex);
    return s;
}

void BroadcastSettingsChanged(HWND self, const wchar_t* windowClass) {
    struct Ctx {
        HWND           self;
        const wchar_t* cls;
    } ctx{self, windowClass};
    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
            const auto* c = reinterpret_cast<const Ctx*>(lp);
            wchar_t cls[64];
            if (w != c->self && GetClassNameW(w, cls, 64) && wcscmp(cls, c->cls) == 0)
                PostMessageW(w, kSettingsChangedMessage, 0, 0);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
}
