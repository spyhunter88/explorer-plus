#include "Settings.h"

#include <string>

#include "win32/Win32Util.h"

const UINT kSettingsChangedMessage = RegisterWindowMessageW(L"ExplorerPlus.SettingsChanged");

bool ReadSharedSettings(const Path& file, SharedSettings& out) {
    std::string text;
    if (!win32::ReadWholeFile(file, text)) return false;
    out = ParseSharedSettings(text);
    return true;
}

void WriteSharedSettings(const Path& file, const SharedSettings& s) {
    (void)win32::WriteFileAtomic(file, SerializeSharedSettings(s));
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

FolderPrefs LoadFolderPrefs(const Path& file, const PathKeyFn& key) {
    std::string text;
    if (!win32::ReadWholeFile(file, text)) return {};
    return ParseFolderPrefs(text, key);
}

FolderPrefs UpdateFolderPrefs(const Path& file, const PathKeyFn& key,
                              const std::function<void(FolderPrefs&)>& edit) {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\ExplorerPlus.Folders");
    const DWORD wait = mutex ? WaitForSingleObject(mutex, 2000) : WAIT_FAILED;
    const bool locked = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;

    FolderPrefs prefs = LoadFolderPrefs(file, key);
    edit(prefs);
    (void)win32::WriteFileAtomic(file, SerializeFolderPrefs(prefs));

    if (locked) ReleaseMutex(mutex);
    if (mutex) CloseHandle(mutex);
    return prefs;
}

FileUsage LoadFileUsage(const Path& file, const PathKeyFn& key) {
    std::string text;
    if (!win32::ReadWholeFile(file, text)) return {};
    return ParseFileUsage(text, key);
}

FileUsage UpdateFileUsage(const Path& file, const PathKeyFn& key, const std::function<void(FileUsage&)>& edit) {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\ExplorerPlus.Usage");
    const DWORD wait = mutex ? WaitForSingleObject(mutex, 2000) : WAIT_FAILED;
    const bool locked = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    FileUsage usage = LoadFileUsage(file, key);
    edit(usage);
    (void)win32::WriteFileAtomic(file, SerializeFileUsage(usage));
    if (locked) ReleaseMutex(mutex);
    if (mutex) CloseHandle(mutex);
    return usage;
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
