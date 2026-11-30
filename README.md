# ExplorerPlus

[![Build](../../actions/workflows/build.yml/badge.svg)](../../actions/workflows/build.yml)

A fast, dual-pane file manager for Windows 10/11 that looks and feels like File Explorer — with two panes, tabs,
workspaces and the tools power users need when they work with a lot of files.

Written in C++20: a portable core (shared between platforms) plus a native Windows UI rendered with Direct2D.
An AppKit UI for macOS is in progress.

> Tài liệu chi tiết (tiếng Việt) nằm trong thư mục [GUIDE](GUIDE/README.md).

### Windows

![Two panes, several tabs per pane](docs/screenshots/dual-pane.png)

![Large icons with the preview pane](docs/screenshots/large-icons-preview.png)

### macOS

![Two panes, several tabs per pane (macOS)](docs/screenshots/macos-dual-pane.png)

![Large icons with the preview pane (macOS)](docs/screenshots/macos-large-icons-preview.png)

## Features

- **One or two panes**, each with its own tabs (Ctrl+\\). Drag tabs between panes or windows, or drop one outside to
  tear it into a new window.
- **Four views** — Details, List, Small icons, Large icons (with image / video / PDF thumbnails). Sort order is
  remembered per folder.
- **Explorer-style address bar** with breadcrumbs, Back / Forward history and a *This PC* page.
- **Preview pane** (Alt+P): large thumbnails, text with selection and copy, SVG, and inline playback of video and
  animated GIF / WebP.
- **Quick search** (Ctrl+F): a Spotlight-style popup listing your most-used files; type to filter by name,
  accent- and case-insensitive. **Full search** by name and content (F3 / Ctrl+E) runs in the background.
- **Sidebar**: Quick access (shared with Explorer), Pinned folders, Workspaces, Recent, This PC tree with drive usage.
- **Workspaces**: save the tabs of both panes under a name and reopen them in one click.
- **Background file operations**: copy / move / delete queued per drive, with Pause / Cancel and a side-by-side
  conflict dialog — or use the Windows dialogs if you prefer.
- **Drag & drop and clipboard** interoperate with Explorer, the Desktop, WinRAR / 7-Zip and mail attachments.
- **Context menu**: a compact Windows 11-style menu (Compress to ZIP, Extract, Open Terminal, Eject / Format for USB
  drives…) or the full Explorer menu.
- **Windows integration** (per-user, no admin rights): Win+E opens ExplorerPlus, "Open with ExplorerPlus" in
  Explorer's menu, replace Explorer as the default folder handler, taskbar jump list.
- **Portable mode**: put an empty `ExplorerPlus.datadir` file next to the exe to keep settings beside it.

Full list and usage: [GUIDE/FEATURES.md](GUIDE/FEATURES.md) · Changes: [CHANGELOG.md](CHANGELOG.md)

## Download

Grab the latest build from the [Releases](../../releases) page:

| File | Description |
|---|---|
| `ExplorerPlus-<version>-win-x64.zip` | Portable — unzip and run `ExplorerPlus.exe` |
| `ExplorerPlus-<version>-setup.exe` | Installer (per-user) |
| `ExplorerPlus-<version>-macos-arm64.zip` | macOS app, **experimental** (ad-hoc signed — see below) |

Requirements: Windows 10 1703+ or Windows 11, x64. No VC++ Redistributable needed (the CRT is linked statically).

The macOS build is not notarized. After unzipping, remove the quarantine flag before the first launch:

```bash
xattr -dr com.apple.quarantine ExplorerPlus.app
```

## Building from source

### Windows

Requires Visual Studio 2022 (MSVC, C++ desktop workload), CMake ≥ 3.21 and Ninja. From a *Developer PowerShell for
VS 2022*:

```powershell
cmake -B build -S . -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

Package a release (portable zip + Inno Setup installer if `ISCC.exe` is installed) into `dist/`:

```powershell
powershell -ExecutionPolicy Bypass -File tools\package.ps1
```

### macOS (Apple Silicon, macOS 13+)

Requires Xcode 15+ (or the Command Line Tools), CMake and Ninja (`brew install cmake ninja`):

```bash
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0
cmake --build build
ctest --test-dir build --output-on-failure
```

### Core only (any OS)

```bash
cmake -B build -S . -DDNFM_BUILD_APP=OFF -DDNFM_BUILD_PLATFORM=OFF
cmake --build build && ctest --test-dir build
```

More: [GUIDE/DEVELOPMENT.md](GUIDE/DEVELOPMENT.md), [GUIDE/compatibility/MACOS.md](GUIDE/compatibility/MACOS.md).

## Continuous integration

[`.github/workflows/build.yml`](.github/workflows/build.yml) builds and tests on Windows and macOS for every push and
pull request, and uploads the packages as workflow artifacts. Pushing a tag such as `v0.10.0` also creates a GitHub
Release with the Windows zip + installer and the macOS zip attached.

```bash
git tag v0.10.0 && git push origin v0.10.0
```

The tag should match `project(ExplorerPlus VERSION …)` in `CMakeLists.txt`.

## Project layout

| Path | Contents |
|---|---|
| `src/core` | Platform-independent C++20 core: tabs, job queue, search, persistence |
| `src/platform/win32`, `src/platform/macos` | File system, directory watcher, icons, environment per OS |
| `src/ui/win32` | Windows UI (Win32 + Direct2D / DirectWrite) |
| `src/ui/macos` | macOS UI (AppKit, Objective-C++) |
| `tests` | Core and platform tests (run with CTest) |
| `tools` | Packaging scripts, installer, icon generators |
| `docs/ARCHITECTURE.md` | Architecture: layers, threads, data, UI |

## Version

Current version: **0.10.0** — see [GUIDE/VERSION.md](GUIDE/VERSION.md). Settings → *About* shows the exact version,
build date and commit of the running build.

## License

[MIT](LICENSE)
