<#
.SYNOPSIS
  Build lại ExplorerPlus khi app đang chạy: đóng app → đổi tên exe cũ → build → thay exe → (tuỳ chọn) chạy lại.

.DESCRIPTION
  App đang chạy khoá ExplorerPlus.exe nên linker báo LNK1168. Script này:
    1. Đóng mọi tiến trình ExplorerPlus chạy từ exe đích (hoặc exe trong thư mục build):
       gửi lệnh đóng cửa sổ để app kịp lưu phiên, quá -TimeoutSec giây thì buộc dừng.
    2. Đổi tên exe cũ thành ExplorerPlus.exe.old (Windows cho đổi tên cả file đang bị khoá).
    3. Build (cmake + ninja). Build lỗi thì trả exe cũ về chỗ cũ.
    4. Nếu -Target khác exe trong thư mục build (vd. bản cài ở %LOCALAPPDATA%\Programs\ExplorerPlus):
       copy exe vừa build đè lên đích.
    5. -Test: chạy ctest. -Run: mở lại app.
  Các file *.old còn bị khoá sẽ được xoá ở lần chạy sau.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\dev-update.ps1 -BuildDir build-r3 -Run
.EXAMPLE
  # Thay bản đã cài bằng bản Release vừa build
  powershell -ExecutionPolicy Bypass -File tools\dev-update.ps1 -BuildDir build-release -Config Release `
      -Target "$env:LOCALAPPDATA\Programs\ExplorerPlus\ExplorerPlus.exe" -Run
.EXAMPLE
  # Chỉ đóng app và thay exe, không build
  powershell -ExecutionPolicy Bypass -File tools\dev-update.ps1 -BuildDir build-r3 -NoBuild -Target D:\Apps\ExplorerPlus.exe
#>
param(
    [string]$BuildDir = 'build',
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'Debug',
    [string]$Target = '',          # exe cần thay; mặc định: exe trong thư mục build
    [int]$TimeoutSec = 5,          # chờ app tự đóng trước khi buộc dừng
    [switch]$Force,                # buộc dừng ngay, không chờ app lưu phiên
    [switch]$NoBuild,
    [switch]$Test,
    [switch]$Run
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$exeName = 'ExplorerPlus.exe'
if (-not [IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $root $BuildDir }
$builtExe = [IO.Path]::GetFullPath((Join-Path $BuildDir $exeName))
$targetExe = if ($Target) { [IO.Path]::GetFullPath($Target) } else { $builtExe }
$inPlace = [string]::Equals($targetExe, $builtExe, [StringComparison]::OrdinalIgnoreCase)

# --- 1. Đóng app ---
function Get-AppProcesses {
    # Chỉ những exe sẽ bị ghi đè: exe đích, và exe trong thư mục build nếu có build.
    $paths = @($targetExe)
    if (-not $NoBuild) { $paths += $builtExe }
    Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($exeName)) -ErrorAction SilentlyContinue | Where-Object {
        $p = $_.Path
        $p -and ($paths | Where-Object { [string]::Equals($_, $p, [StringComparison]::OrdinalIgnoreCase) })
    }
}

$procs = @(Get-AppProcesses)
if ($procs.Count) {
    Write-Host "Đóng $($procs.Count) tiến trình: $(($procs | ForEach-Object Id) -join ', ')"
    if (-not $Force) {
        foreach ($p in $procs) { [void]$p.CloseMainWindow() }   # WM_CLOSE: app lưu phiên trước khi thoát
        $deadline = (Get-Date).AddSeconds($TimeoutSec)
        while ((Get-Date) -lt $deadline -and @(Get-AppProcesses).Count) { Start-Sleep -Milliseconds 200 }
    }
    $left = @(Get-AppProcesses)
    if ($left.Count) {
        # Còn cửa sổ phụ, hoặc app đang hỏi "Đang có thao tác file chưa xong".
        Write-Warning "Buộc dừng: $(($left | ForEach-Object Id) -join ', ') (phiên làm việc lần này không được lưu)"
        $left | Stop-Process -Force
        $left | ForEach-Object { $_.WaitForExit(5000) | Out-Null }
    }
}

# --- 2. Đổi tên exe cũ ---
function Move-Aside([string]$file) {
    if (-not (Test-Path -LiteralPath $file)) { return $null }
    $dir = Split-Path $file
    # Dọn các bản .old cũ không còn bị khoá.
    Get-ChildItem -LiteralPath $dir -Filter "$exeName.old*" -ErrorAction SilentlyContinue |
        ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue }
    $aside = "$file.old"
    if (Test-Path -LiteralPath $aside) { $aside = "$file.old-$(Get-Date -Format yyyyMMddHHmmss)" }
    Move-Item -LiteralPath $file -Destination $aside
    Write-Host "Đổi tên: $file → $(Split-Path $aside -Leaf)"
    return $aside
}

function Restore-Aside([string]$aside, [string]$file) {
    if ($aside -and -not (Test-Path -LiteralPath $file) -and (Test-Path -LiteralPath $aside)) {
        Move-Item -LiteralPath $aside -Destination $file
        Write-Warning "Đã trả lại exe cũ: $file"
    }
}

$builtAside = $null
$targetAside = $null
if (-not $NoBuild) { $builtAside = Move-Aside $builtExe }   # để linker ghi được exe mới

# --- 3. Build ---
if (-not $NoBuild) {
    try {
        if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
            $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
            if (-not (Test-Path $vswhere)) { throw 'Không tìm thấy vswhere.exe: hãy chạy trong Developer PowerShell for VS 2022.' }
            $vs = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
            if (-not $vs) { throw 'Không tìm thấy Visual Studio có MSVC x64.' }
            cmd /c "`"$(Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat')`" >nul && set" | ForEach-Object {
                if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
            }
        }
        if (-not (Test-Path (Join-Path $BuildDir 'build.ninja'))) {
            cmake -S . -B $BuildDir -G Ninja "-DCMAKE_BUILD_TYPE=$Config" | Out-Host
            if ($LASTEXITCODE) { throw 'cmake configure thất bại' }
        }
        cmake --build $BuildDir | Out-Host
        if ($LASTEXITCODE) { throw 'build thất bại' }
    } catch {
        Restore-Aside $builtAside $builtExe
        throw
    }
}
if (-not (Test-Path -LiteralPath $builtExe)) { throw "Không có exe đã build: $builtExe" }

# --- 4. Thay exe đích ---
if (-not $inPlace) {
    New-Item -ItemType Directory -Force (Split-Path $targetExe) | Out-Null
    $targetAside = Move-Aside $targetExe
    try {
        Copy-Item -LiteralPath $builtExe -Destination $targetExe
    } catch {
        Restore-Aside $targetAside $targetExe
        throw
    }
    Write-Host "Copy: $builtExe → $targetExe"
}
Write-Host "Xong: $targetExe ($((Get-Item -LiteralPath $targetExe).LastWriteTime))"

# --- 5. Test / chạy lại ---
if ($Test -and -not $NoBuild) {
    ctest --test-dir $BuildDir --output-on-failure | Out-Host
    if ($LASTEXITCODE) { throw 'test thất bại' }
}
if ($Run) {
    Start-Process -FilePath $targetExe -WorkingDirectory (Split-Path $targetExe)
    Write-Host 'Đã mở lại app.'
}
