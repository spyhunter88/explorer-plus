#include "win32/DeviceEject.h"
#include "win32/Win32Util.h"
#include <cfgmgr32.h>
#include <setupapi.h>
#include <winioctl.h>
#include <vector>

namespace {

// GUID_DEVINTERFACE_DISK của winioctl.h, khai báo lại để không phải dùng initguid.h.
constexpr GUID kDiskInterface = {0x53f56307, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};

// Số thiết bị của volume / đĩa `path`. Mở với quyền truy cập 0: không cần quyền quản trị, không đọc đĩa.
bool DeviceNumber(const wchar_t* path, STORAGE_DEVICE_NUMBER& out) {
    win32::UniqueHandle h(CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!h.Valid()) return false;
    DWORD bytes = 0;
    return DeviceIoControl(h.Get(), IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &out, sizeof(out), &bytes,
                           nullptr) != FALSE;
}

// Nút thiết bị (Device Manager) của đĩa vật lý số `number`, hoặc 0 nếu không thấy.
DEVINST DiskDevInst(DWORD number) {
    HDEVINFO set = SetupDiGetClassDevsW(&kDiskInterface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return 0;
    DEVINST found = 0;
    SP_DEVICE_INTERFACE_DATA iface{};
    iface.cbSize = sizeof(iface);
    for (DWORD i = 0; !found && SetupDiEnumDeviceInterfaces(set, nullptr, &kDiskInterface, i, &iface); ++i) {
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &size, nullptr);
        if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<BYTE> buffer(size);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA info{};
        info.cbSize = sizeof(info);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, size, nullptr, &info)) continue;
        STORAGE_DEVICE_NUMBER n{};
        if (DeviceNumber(detail->DevicePath, n) && n.DeviceType == FILE_DEVICE_DISK && n.DeviceNumber == number)
            found = info.DevInst;
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

} // namespace

bool EjectUsbDrive(wchar_t letter, std::wstring& error) {
    const wchar_t volume[] = {L'\\', L'\\', L'.', L'\\', letter, L':', L'\0'};
    STORAGE_DEVICE_NUMBER number{};
    DEVINST disk = 0;
    // Volume trải trên nhiều đĩa (dynamic disk, Storage Spaces) không có số thiết bị → không gỡ.
    if (DeviceNumber(volume, number) && number.DeviceType == FILE_DEVICE_DISK) disk = DiskDevInst(number.DeviceNumber);
    if (!disk) {
        error = L"Windows couldn't find the USB device this drive is on.";
        return false;
    }
    // Thiết bị USB là nút cha của đĩa (USBSTOR / UASPStor): gỡ nút cha như "Safely Remove Hardware";
    // nút cha không gỡ được (không phải thiết bị rút ra được) thì thử chính đĩa.
    std::vector<DEVINST> targets;
    DEVINST parent = 0;
    if (CM_Get_Parent(&parent, disk, 0) == CR_SUCCESS) targets.push_back(parent);
    targets.push_back(disk);

    PNP_VETO_TYPE veto = PNP_VetoTypeUnknown;
    for (DEVINST target : targets) {
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (attempt) Sleep(400);
            veto = PNP_VetoTypeUnknown;
            wchar_t vetoName[MAX_PATH] = {};
            // Truyền chỗ nhận lý do từ chối: Windows không tự hiện hộp thoại, app báo lỗi bằng lời của mình.
            const CONFIGRET cr = CM_Request_Device_EjectW(target, &veto, vetoName, MAX_PATH, 0);
            if (cr == CR_SUCCESS && veto == PNP_VetoTypeUnknown) return true;
            if (veto != PNP_VetoOutstandingOpen) break;   // chỉ "đang được mở" là có thể tự hết sau chốc lát
        }
        if (veto == PNP_VetoOutstandingOpen) break;   // đĩa đang bị dùng: thử nút khác cũng vậy
    }
    error = veto == PNP_VetoOutstandingOpen
                ? L"The drive is in use. Close the files, programs and windows that use it, then try again."
                : L"Windows can't eject this device right now. Try again, or use \"Show more options\".";
    return false;
}
