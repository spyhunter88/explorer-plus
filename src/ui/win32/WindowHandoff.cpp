#include "WindowHandoff.h"

#include <algorithm>

namespace window_handoff {
namespace {

constexpr const wchar_t* kLastActiveProp = L"ExplorerPlus.LastActive";   // GetTickCount64 lúc kích hoạt gần nhất
constexpr UINT kSendTimeoutMs = 5000;            // cửa sổ treo / đang bận lâu: bỏ qua, mở cửa sổ mới
constexpr DWORD kMaxPayloadBytes = 4u << 20;     // gói lớn bất thường: không đọc

std::wstring ProcessImage(HANDLE process) {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = static_cast<DWORD>(path.size());
        if (QueryFullProcessImageNameW(process, 0, path.data(), &n)) {
            path.resize(n);
            return path;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || path.size() >= 32768) return {};
        path.resize(path.size() * 2);
    }
}

std::wstring ProcessImage(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    std::wstring path = ProcessImage(process);
    CloseHandle(process);
    return path;
}

bool SameText(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

struct Candidate {
    HWND      hwnd;
    DWORD     pid;
    ULONG_PTR lastActive;
};

struct Search {
    const wchar_t*         className;
    std::wstring           exe;
    DWORD                  self;
    std::vector<Candidate> found;
};

BOOL CALLBACK Collect(HWND w, LPARAM lp) {
    auto& s = *reinterpret_cast<Search*>(lp);
    wchar_t cls[96];
    if (!GetClassNameW(w, cls, ARRAYSIZE(cls)) || wcscmp(cls, s.className) != 0) return TRUE;
    // Ẩn = đang chạy nền chờ copy xong (cửa sổ đã đóng). Bị vô hiệu = đang mở hộp thoại modal: đừng chen tab vào.
    if (!IsWindowVisible(w) || !IsWindowEnabled(w)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == 0 || pid == s.self) return TRUE;
    // Chỉ cửa sổ của cùng exe: bản dev / portable / bản cài không nhận tab của nhau.
    if (const std::wstring exe = ProcessImage(pid); exe.empty() || !SameText(exe, s.exe)) return TRUE;
    s.found.push_back({w, pid, reinterpret_cast<ULONG_PTR>(GetPropW(w, kLastActiveProp))});
    return TRUE;
}

} // namespace

void MarkActive(HWND hwnd) {
    SetPropW(hwnd, kLastActiveProp, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(GetTickCount64())));
}

void Unmark(HWND hwnd) { RemovePropW(hwnd, kLastActiveProp); }

bool SendToRunningWindow(const wchar_t* className, const std::vector<std::wstring>& paths) {
    if (paths.empty()) return false;
    Search s{className, ProcessImage(GetCurrentProcess()), GetCurrentProcessId(), {}};
    if (s.exe.empty()) return false;
    EnumWindows(Collect, reinterpret_cast<LPARAM>(&s));
    if (s.found.empty()) return false;
    // Dùng gần nhất trước; cùng thời điểm (bản cũ không ghi thuộc tính) thì theo thứ tự Z (EnumWindows: trên cùng trước).
    std::stable_sort(s.found.begin(), s.found.end(),
                     [](const Candidate& a, const Candidate& b) { return a.lastActive > b.lastActive; });

    std::wstring blob;
    for (const std::wstring& p : paths) {
        blob += p;
        blob.push_back(L'\0');
    }
    COPYDATASTRUCT data{kOpenPathsData, static_cast<DWORD>(blob.size() * sizeof(wchar_t)), blob.data()};
    for (const Candidate& c : s.found) {
        // Tiến trình này được Shell cho quyền lên foreground: chuyển quyền đó cho cửa sổ nhận.
        AllowSetForegroundWindow(c.pid);
        DWORD_PTR result = FALSE;
        if (!SendMessageTimeoutW(c.hwnd, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
                                 SMTO_ABORTIFHUNG | SMTO_BLOCK, kSendTimeoutMs, &result) ||
            result != TRUE)
            continue;   // đã đóng, bản cũ (trả FALSE), khác mức quyền (UIPI chặn), treo
        SetForegroundWindow(c.hwnd);   // cửa sổ nhận cũng tự làm; tiến trình này chắc chắn có quyền
        return true;
    }
    return false;
}

std::optional<std::vector<std::wstring>> ReadPaths(const COPYDATASTRUCT& data) {
    if (data.dwData != kOpenPathsData || !data.lpData || data.cbData == 0 || data.cbData > kMaxPayloadBytes ||
        data.cbData % sizeof(wchar_t) != 0)
        return std::nullopt;
    const auto* text = static_cast<const wchar_t*>(data.lpData);
    const size_t count = data.cbData / sizeof(wchar_t);
    std::vector<std::wstring> paths;
    size_t start = 0;
    for (size_t i = 0; i <= count; ++i) {
        if (i < count && text[i] != L'\0') continue;
        if (i > start) paths.emplace_back(text + start, i - start);   // chuỗi cuối thiếu L'\0' vẫn nhận
        start = i + 1;
    }
    if (paths.empty()) return std::nullopt;
    return paths;
}

} // namespace window_handoff
