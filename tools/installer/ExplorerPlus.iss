; Bộ cài ExplorerPlus (Inno Setup 6). Không chạy trực tiếp: dùng tools\package.ps1 (truyền AppVersion, SourceDir).
;
; - Cài cho người dùng hiện tại (không cần quyền admin): %LOCALAPPDATA%\Programs\ExplorerPlus.
; - Cài đè bản cũ (cùng AppId): đóng ExplorerPlus đang chạy (kể cả tiến trình nền bắt Win+E) qua Restart Manager.
; - Gỡ cài đặt: `ExplorerPlus.exe --unregister` xoá menu chuột phải, "Replace default", Win+E, jump list.
;   Dữ liệu người dùng (%APPDATA%\ExplorerPlus: phiên, workspaces) được giữ lại.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef SourceDir
  #error SourceDir chưa được định nghĩa (thư mục chứa ExplorerPlus.exe)
#endif

[Setup]
AppId={{79049281-4A90-4B7E-A600-57C7FF911961}
AppName=ExplorerPlus
AppVersion={#AppVersion}
AppVerName=ExplorerPlus {#AppVersion}
VersionInfoVersion={#AppVersion}
DefaultDirName={localappdata}\Programs\ExplorerPlus
DefaultGroupName=ExplorerPlus
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Windows 10 1703+ (Per-Monitor DPI v2, Direct2D SVG).
MinVersion=10.0.15063
UninstallDisplayIcon={app}\ExplorerPlus.exe
UninstallDisplayName=ExplorerPlus
OutputBaseFilename=ExplorerPlus-{#AppVersion}-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=force
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#SourceDir}\ExplorerPlus.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\CHANGELOG.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\ExplorerPlus"; Filename: "{app}\ExplorerPlus.exe"
Name: "{autodesktop}\ExplorerPlus"; Filename: "{app}\ExplorerPlus.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\ExplorerPlus.exe"; Description: "{cm:LaunchProgram,ExplorerPlus}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{app}\ExplorerPlus.exe"; Parameters: "--unregister"; Flags: runhidden waituntilterminated; RunOnceId: "Unregister"
