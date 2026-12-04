# Version information

> Tiếng Việt: [VERSION.md](VERSION.md). Keep both files in sync when you bump the version.

| | |
|---|---|
| Current version | **0.10.4** (2026-12-03) |
| Application name | ExplorerPlus (before 0.8.0: *Dual File Manager* / `DualNativeFileManager`) |
| Release platform | Windows 10 1703+ / Windows 11, x64 |
| Change history | [CHANGELOG.md](../CHANGELOG.md) (Vietnamese) |

## Numbering rules

- Follows [SemVer](https://semver.org/). The 0.x line is still in development: the format of the session files
  (`session.txt`, `settings.txt`...) may change between versions without a compatibility guarantee.
- `CHANGELOG.md` follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/): unreleased changes go under
  *[Chưa phát hành]* (Unreleased).
- Versions before 0.7.0 were renumbered from the commit history.

## Where the version comes from

`project(ExplorerPlus VERSION x.y.z)` in `CMakeLists.txt` is the single source. From it:

- `app.rc` writes VERSIONINFO into the exe (Properties → Details; the installer / updater reads it to compare
  versions).
- `tools/package.ps1` names the packages `ExplorerPlus-x.y.z-win-x64.zip` / `-setup.exe`.
- `cmake/BuildInfo.cmake` generates `BuildInfo.h` (in the build directory) on every build: version, **build date** and
  **commit hash**. Settings → *About* shows these three, with a *Copy details* button. The hash comes from
  `git rev-parse --short=10 HEAD`, with a `-dirty` suffix if there are uncommitted changes; without git or outside a
  repository it is `unknown`.

## Bumping the version

1. Change the number in `project(… VERSION …)` in `CMakeLists.txt`.
2. In `CHANGELOG.md`, rename the *[Chưa phát hành]* section to `## [x.y.z] — YYYY-MM-DD` and open a new, empty
   *[Chưa phát hành]* section above it.
3. Update the table at the top of this page and of [VERSION.md](VERSION.md), and the version line in `README.md`.
4. Run `tools/package.ps1` to build the packages, or push a `vX.Y.Z` tag to let CI create the GitHub Release.

## Upgrading from the old app (before 0.8.0)

On first run, ExplorerPlus copies `session.txt` and `workspaces.txt` from `%APPDATA%\DualNativeFileManager` (if the
new folder doesn't exist yet), removes the Windows integrations registered under the old name, and turns the same
options back on under the new name. The old data folder is left in place.
