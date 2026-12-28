# AGENTS.md — guide for AI assistants working on Tag Navigator

Read this first. It tells you what the project is, how to set up a new computer, how to build and
test, and the design rules that must not be broken.

## What this is

Tag Navigator: a Windows desktop app (C++17, Qt 6 Widgets, SQLite via Qt SQL) to find files by tags.
The user tags files, then filters by one or more tags (AND / OR) and opens the file. Personal side
project, may be shared later. Owner: Denny (GitHub: sc2liao).

Status: v0.3. The version is set once, in `project()` of `CMakeLists.txt`, and shown
in Help > About. Builds locally with MinGW and in CI with MSVC; warnings are on for every target
(`-Wall -Wextra` / `/W4`), keep the build free of them. Check the latest GitHub Actions run before
assuming anything.

## Set up a new Windows computer

Pick ONE route.

**A. Only use GitHub's build (nothing to install).**
Push to `main`; `.github/workflows/build.yml` builds on `windows-latest` with Qt 6.8 (MSVC kit,
Ninja, `ilammy/msvc-dev-cmd`), runs the tests, and uploads artifact `TagNavigator-windows`
(zip with the Qt runtime). Tag `v*` also publishes a release.

**B. Local build with MinGW (simplest local setup).**
1. Install Qt with the Qt Online Installer (free Qt account). Tick: Qt 6.x → *MinGW 64-bit*; Developer
   and Designer Tools → *MinGW 64-bit compiler*, *CMake*, *Ninja* (Qt Creator optional).
2. From the repo root in PowerShell:
   `powershell -ExecutionPolicy Bypass -File build_local.ps1`
   It auto-finds everything under `C:\Qt` (override with `$env:QT_ROOT`), configures, builds,
   runs tests, and bundles `dist\TagNavigator\TagNavigator.exe` with `windeployqt`.
3. Or open `CMakeLists.txt` in Qt Creator, choose the *Desktop Qt 6.x MinGW 64-bit* kit, Build/Run.

**C. Linux / macOS (core library + tests only, for AI sandboxes).**
The code under `src/core` has Windows-only parts behind `#ifdef Q_OS_WIN` with neutral fallbacks,
so the unit tests run anywhere Qt 6 is installed. Debian/Ubuntu:
`sudo apt install cmake ninja-build g++ qt6-base-dev libqt6sql6-sqlite`
then `cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure`.
(CMake needs Qt Widgets too: the app and `test_models` link it. `test_models` runs headless on Qt's
"offscreen" platform; the app itself cannot be run headless.)

Required packages in short: Qt 6.5+ (Core, Gui, Widgets, Sql with the SQLite driver, Network, Test),
CMake 3.21+, a C++17 compiler (MinGW 13 or MSVC 2022+), Ninja recommended. No other dependencies.
`pip`/`npm` are not used.

## Build and test commands

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<Qt kit dir>
cmake --build build --parallel
ctest --test-dir build --output-on-failure      # test_librarydb (GUI-less) + test_models (offscreen)
```
Targets: `tagnav_core` (static lib, no widgets), `TagNavigator` (the app), `test_librarydb`,
`test_models` (the table models, on the "offscreen" platform; CTest sets `QT_QPA_PLATFORM`).

## Code map

```
src/core/LibraryDb.*       ONE SQLite file, synchronous, NOT thread safe. Schema, tag/query, relink, JSON export.
src/core/Library.*         UI-thread handle + LibraryWorker on its own QThread. State Online/Offline/Disabled.
src/core/LibraryManager.*  All libraries: routing by path, all files of each library kept in memory and searched
                           there, merged tags, USB detection, QSettings, backups.
src/core/QueryFilter.*     The search on one FileRecord: tags AND/OR, excluded tags, name/note text, min. rating.
src/core/NaturalSort.*     naturalCompare(): "file2" before "file10", as in Explorer (table sorting).
src/core/pathutil.h        pathIsUnder, parentPath, lowerCase (= toLower, fast for ASCII; used for path keys).
src/core/appsettings.h     appSettings(): the per-computer settings file.
src/core/DriveWatcher.*    WM_DEVICECHANGE (debounced) + 5 s poll.
src/core/platform.*        Win32: volume serial, NTFS file id, statFile (size, time and id in one call),
                           show in Explorer (SHOpenFolderAndSelectItems). Neutral stubs elsewhere.
src/core/fileops.*         Explorer-style move/copy/rename/recycle/delete (IFileOperation), "Open with" dialog,
                           "Send to" shortcut (IShellLinkW), AllowSetForegroundWindow.
                           Returns (old,new) paths; LibraryManager::pathsMoved/pathsDeleted make tags follow.
src/core/ZipArchive.*      Stored (uncompressed) ZIP writer for "Zip selected / all results". No dependency.
src/ui/*                   MainWindow (tabs: Browse folder / Tagged files), FileTableModel (sorts itself, no proxy), FolderModel (reads folders on a helper thread; + FolderFilterProxy), PreviewPane, ShellPreview (Windows preview handlers), TagPickDialog, TagManagerDialog, LibraryDialog (shows each db location, Show in Explorer, backup folder), TagChips (tag colours, swatches, chip delegate).
tests/test_librarydb.cpp   Database-layer tests (+ migration from schema 1, tag colours, ratings/notes, zip round trip,
                           foreign files, folder-by-folder file check, natural order, path helpers).
tests/test_models.cpp      FileTableModel / FolderModel: natural order, selection kept on sort and refresh, newest
                           folder request wins, tag filter and folder summaries.
build_local.ps1            One-step local MinGW build.
```

## Design rules (do not break these)

1. **Libraries are independent.** One SQLite file per library (a local one per computer, one per USB
   drive at `<drive>\.tagnav\tags.db`). Never use SQLite `ATTACH` to join them; results are queried per
   library and merged in C++ (`LibraryManager`). A vanished drive must only remove its own rows.
2. **One thread per library.** All DB work runs in that library's `LibraryWorker`. The UI thread never
   touches SQLite. A `QSqlDatabase` connection is only used on the thread that opened it.
3. **Errors never crash on drive removal.** Every DB call checks for failure; storage errors
   (`SQLITE_IOERR/CANTOPEN/CORRUPT/NOTADB/READONLY/FULL`, or the file vanishing) set `ioError()` and
   the library goes Offline. Offline libraries' rows are removed from the display immediately.
4. **Paths.** USB-style library (db inside a `.tagnav` folder): paths stored *relative to the drive
   root*, never the drive letter; the drive is recognised by volume serial number. Other libraries:
   absolute paths. Use forward slashes and `QDir::cleanPath` internally; `rel_path` is `COLLATE NOCASE`.
5. **Only files with something to keep are stored.** A file with no tags, no rating and no note is
   deleted from the library (`LibraryDb::dropOrphanFiles`, checked for the files an edit touched);
   unused tags too (`dropUnusedTags`).
6. **USB-safe SQLite settings:** `journal_mode=DELETE` (not WAL), `synchronous=FULL`, short
   transactions, `foreign_keys=ON`.
7. **Never modify a foreign SQLite file.** `open()` requires the `meta` row `app='tagnav'` before it
   changes anything (no PRAGMA first). `create=true` only turns a new or empty file into a library.
8. **Tag names are case-insensitive** (`COLLATE NOCASE`); they are matched by name across libraries.
9. **Schema changes** need a bump of `LibraryDb::kSchemaVersion` and a migration in `ensureSchema`;
   an older app must refuse a newer database.
10. `src/core` must stay free of Qt Widgets so it can be unit tested without a GUI.

## Conventions

- C++17, namespace `tagnav`, Qt style, 4-space indent, `QStringLiteral` for literals.
- Error convention in `LibraryDb`: functions taking `QString* err` set it to a **non-empty** text on
  failure; callers treat a non-empty `err` as failure. `-1` is the failure value for count-returning functions.
- Cross-thread signals use new-style (pointer-to-member) connections only.
- UI strings go through `tr()`.
- Add or update tests in `tests/test_librarydb.cpp` for any change in `LibraryDb`, and in
  `tests/test_models.cpp` for the table models.
- Case-insensitive keys for paths and names: `lowerCase()` from `pathutil.h` (same result as
  `QString::toLower()`, several times faster for ASCII; it matters at 100 000 files).
- Code that runs once per file (thousands of times) is measured before and after a change.

## Known limits / next steps

- Edits made while a library is offline are refused with a message, not queued.
- No JSON import: the only JSON is the automatic backup of local libraries (`%APPDATA%/TagNavigator/backups`),
  a readable copy for manual recovery. Written at most every 10 minutes after a change and on exit
  (`LibraryManager::flushBackups`); the last version of each of the previous days is kept as
  `<name>-yyyy-MM-dd.tags.json` (7 copies). USB libraries need none (the db travels with the drive).
- Preview: images and text (first 256 KB; known text extensions, or any file that decodes as text
  with hardly any control characters) are read on a worker thread (`PreviewPane::startDecode`,
  120 ms debounce, results for an older selection are dropped). PDF, Office and other types use the
  preview handlers installed in Windows (`ShellPreview`: IPreviewHandler, out of process first,
  stream opened with deny-none sharing), switchable in View > Document previews (default on).
  `PreviewPane::releaseFile` is called before file operations and undo. No video/audio preview.
  Metadata text and `GetVolumeInformation` are still on the UI thread.
- Browse-tab file operations run the shell's IFileOperation on the UI thread (the shell shows its own
  progress window; the main window does not repaint during a long cross-drive move). The folder
  listing itself is read on a helper thread (`FolderModel::setFolder`, the newest request wins;
  `folderReady`). Refresh and file operations update the rows in place, so the selection, current row
  and scroll position stay; pasted, copied and renamed items get selected, Up selects the folder left.
- Files moved/renamed outside the app are found again automatically (`LibraryWorker::autoMaintain` =
  `checkFiles` + `LibraryDb::autoRelink`): NTFS file id via `platform::pathForFileKey` (OpenFileById,
  anywhere on the same volume), then a capped search of the nearest existing old folder (name+size+time,
  or an unambiguous same-folder rename). Runs 3 s after a library connects, when the window is activated
  (at most every 2 min, `LibraryManager::maintainSoon`), every 10 min, and on F5. The folder search is
  only repeated when the missing set changed or after 30 min. Moves to another drive without an id
  match still need *Re-link missing files*. `checkFiles` reads a folder holding 8+ tracked files once
  instead of each file, and a missing folder (or drive) costs one check (`statMany`).
- Search: ticked tags = must have (AND/OR), excluded tags (right-click, `QueryParams::excludeTags`) =
  must NOT have. Saved searches live in the per-computer settings (`savedSearches` array).
  The search runs in memory: `LibraryManager` keeps all files of each online library (read on its
  worker) and filters them with `QueryFilter` (20-40 ms for 120 000 files). An edit reads only that
  library again, 150 ms after the last change; answers arriving within 20 ms make one window update.
  The search ignores case for every letter; tag names in the database use SQLite's NOCASE, which
  only folds ASCII ("Ärger" and "ärger" can be two tags there).
- Tag colours (schema v2, `tags.color` = "#RRGGBB" or ""): tag-list right-click > Color, palette only.
  Shown as swatches in the tag lists and as coloured chips in the Tags columns (`TagChipDelegate`).
  A merge keeps the surviving tag's colour, or takes the old one's if it had none. Undo via
  `UndoStep::TagColor`. Colours are not in the JSON backup.
- Browse tab "All files / Untagged only / Tagged only" (`FolderFilterProxy`): hides files only, folders
  always stay. Changing it does not re-read the folder; `MainWindow::onAllFiles` calls `refilter()`.
- Tagged tab right-click: copy path(s) (or of all results), copy selection / all results to a folder
  (`runFileOp(Copy)`, so tags follow the copies, as in Browse), zip selection / all results
  (`writeZip` in `core/ZipArchive.*`: stored entries, 4 GB / 65535-file limits, runs on a helper thread
  with a Cancel dialog; writes `<name>.zip.part` then renames).
- Tag manager (`TagManagerDialog`; Tags menu or tag-list right-click): rename / merge
  (`LibraryDb::renameTag`) and delete (`LibraryDb::deleteTag`) in every online library; offline
  libraries are reported, not queued. Undo via `UndoStep::TagsReplaced` / `TagRespelled` / `TagsRemoved`.
- Folders are never tagged. "Add tags" on a folder tags every file below it (scan on a helper thread,
  `MainWindow::collectFiles`, progress window with Cancel; hidden files and `.tagnav` skipped); remove
  actions on a folder apply to the tagged files below it. Library jobs are counted (`Library::isBusy`)
  and the status bar shows "Updating tags..." while they run longer than 0.5 s.
- Single instance (`main.cpp`, QLocalServer per user): a second start passes its command-line paths
  to the running copy (`MainWindow::handleExternalPaths`, waits while a dialog is open) and quits.
  Tools > Add to Explorer's "Send to" menu writes `%APPDATA%\Microsoft\Windows\SendTo\Tag Navigator.lnk`;
  files/folders sent there are tagged (folders: every file below). If the shortcut's target no longer
  exists, it is pointed at the running copy on start.
- Undo (Ctrl+Z, `MainWindow::undo`) covers file operations and tag edits made in this app, newest first,
  up to 30 steps, for this session only. No redo. Permanent delete cannot be undone.
- Tables sort themselves with keys worked out once per sort, in natural order (`FileTableModel::sort`,
  `FolderModel::lessThan`): 0.05-0.35 s for 120 000 rows (the old sort proxy took 5-16 s).
- Ratings and notes (schema v3, `files.rating` 0..5, `files.note`): preview pane (stars, note editor
  that saves 1.5 s after typing stops or on focus loss), Tags menu > Rating (Ctrl+0..5), right-click
  > Rating / Edit note. The name filter also searches notes; "minimum rating" combo in the Tags dock
  (`QueryParams::minRating`, also in saved searches). Ratings/notes follow moves and copies
  (`LibraryManager::pathsMoved` -> `restoreMeta`), come back with a Recycle Bin undo, and are in the
  JSON backup. "Remove all tags" keeps them. Undo via `UndoStep::MetaChanged`.
- Schema is v3 (v2: tags.color, v3: files.rating/note). A library opened by this build is upgraded in
  place and then refused by older builds ("created by a newer version"), including USB libraries used
  on other PCs. Update every computer that shares a library. A read-only older database cannot be
  upgraded and goes Offline.

## Environment notes for AI tools

- Some AI tools cannot write into `.github/` (protected path). The workflow file lives at
  `.github/workflows/build.yml`; if you cannot edit it, put the proposed content in another file and
  ask the user to copy it.
- Do not commit `*.db` files or build output (`.gitignore` covers them).
- The user's GitHub repo is private: `sc2liao/tag-file-navigator`.
