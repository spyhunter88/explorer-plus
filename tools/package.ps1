<#
.SYNOPSIS
  Build bản Release của ExplorerPlus và đóng gói vào dist/:
    - ExplorerPlus-<ver>-win-x64.zip        bản portable (giải nén là chạy)
    - ExplorerPlus-<ver>-setup.exe          bộ cài (chỉ khi có Inno Setup 6 — ISCC.exe)

.DESCRIPTION
  Exe được link CRT tĩnh (CMakeLists.txt: CMAKE_MSVC_RUNTIME_LIBRARY) nên chỉ cần Windows 10 1703+ / 11 x64,
  không cần VC++ Redistributable. Script tự nạp môi trường MSVC (vswhere → vcvars64.bat) nếu chưa có `cl`.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\package.ps1
  powershell -ExecutionPolicy Bypass -File tools\package.ps1 -SkipInstaller
#>
param(
    [string]$BuildDir = 'build-release',
    [string]$OutDir = 'dist',
    [switch]$SkipInstaller
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# --- Môi trường MSVC ---
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw 'Không tìm thấy vswhere.exe: hãy chạy trong Developer PowerShell for VS 2022.' }
    $vs = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Không tìm thấy Visual Studio có MSVC x64.' }
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
    Write-Host "MSVC: $vcvars"
    cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
    }
}

# --- Build Release ---
cmake -S . -B $BuildDir -G Ninja -DCMAKE_BUILD_TYPE=Release -DDNFM_BUILD_TESTS=OFF | Out-Host
if ($LASTEXITCODE) { throw 'cmake configure thất bại' }
cmake --build $BuildDir | Out-Host
if ($LASTEXITCODE) { throw 'build thất bại' }

$exe = Join-Path $BuildDir 'ExplorerPlus.exe'
$version = (Select-String -Path (Join-Path $BuildDir 'CMakeCache.txt') -Pattern '^CMAKE_PROJECT_VERSION:STATIC=(.+)$').Matches[0].Groups[1].Value
if (-not $version) { throw 'Không đọc được CMAKE_PROJECT_VERSION' }

# Exe không được phụ thuộc CRT dạng DLL (vcruntime140*.dll, msvcp140*.dll, ucrtbase*.dll).
$deps = (dumpbin /nologo /dependents $exe) -match '\.dll' | ForEach-Object { $_.Trim() }
$crt = $deps | Where-Object { $_ -match '^(vcruntime|msvcp|ucrtbase|api-ms-win-crt)' }
if ($crt) { throw "Exe còn phụ thuộc CRT DLL: $($crt -join ', ')" }

# --- Zip portable ---
New-Item -ItemType Directory -Force $OutDir | Out-Null
$name = "ExplorerPlus-$version-win-x64"
$stage = Join-Path $OutDir $name
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory $stage | Out-Null
Copy-Item $exe, 'README.md', 'CHANGELOG.md' $stage
$zip = Join-Path $OutDir "$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip
Write-Host "Zip:       $zip ($([math]::Round((Get-Item $zip).Length / 1KB)) KB)"

# --- Bộ cài (Inno Setup 6) ---
if ($SkipInstaller) { return }
$iscc = @(
    (Get-Command iscc.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source),
    (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
    (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe'),
    (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $iscc) {
    Write-Warning 'Không có Inno Setup 6 (ISCC.exe): bỏ qua bộ cài. Cài từ https://jrsoftware.org/isinfo.php hoặc: winget install JRSoftware.InnoSetup'
    return
}
& $iscc "/DAppVersion=$version" "/DSourceDir=$((Resolve-Path $stage).Path)" "/O$((Resolve-Path $OutDir).Path)" `
    'tools\installer\ExplorerPlus.iss' | Out-Host
if ($LASTEXITCODE) { throw 'ISCC thất bại' }
Write-Host "Installer: $(Join-Path $OutDir "ExplorerPlus-$version-setup.exe")"
