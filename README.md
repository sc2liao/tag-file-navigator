# Tag Navigator

A Windows file navigator where you give files one or more **tags** and then filter by tags to find
them again. C++ / Qt 6 (Widgets), SQLite for storage.

Status: **v0.1 — first working skeleton.** It has not been compiled or run yet (see "First build").

## What it does

- Tag files (File → Add files / Add folder, or drag & drop from Explorer onto the window).
- Tag panel on the left: check one or more tags, choose **AND** (file has all) or **OR** (any).
  Plus a file-name filter on top. Tag names are case-insensitive (`Work` = `work`).
- Result table: name, tags, folder, size, modified, library. Click a column to sort.
  Double-click opens the file with the default Windows program; right-click for more.
- Preview panel for images; file details for everything else.
- **Libraries**: tags are stored in several independent SQLite databases:
  - one **local** library per computer (`%APPDATA%\TagNavigator\TagNavigator\local.db`)
  - one library **per USB drive**, stored on the drive at `<drive>\.tagnav\tags.db`, so the tags
    travel with the files. Paths there are stored relative to the drive root, so a changed
    drive letter does not matter.
  - Tools → Libraries… lets you add an existing `.db`, create a new one, enable/disable, rename,
    or remove one from the list (the file itself is never deleted).
- **USB unplugged**: its files disappear from the list at once and the library shows as Offline in
  the status bar. When it is plugged back in (even under another drive letter, recognised by the
  volume serial number) it reconnects and the current filter is re-run. Nothing crashes: every
  library has its own thread and connection, and any I/O error just marks that library Offline.
- **Missing files**: Tools → Check files now (F5) greys out files that no longer exist.
  Tools → Re-link missing files… searches a folder for them (same NTFS file ID, or same
  name + size + modified time) and fixes the paths.
- **JSON export / import**: Tools → Export tags. The local library is also backed up
  automatically (3 s after each change) to `%APPDATA%\TagNavigator\TagNavigator\backups\`.

## Source layout

```
src/core/LibraryDb.*      one SQLite file: schema, tag/query/relink/export (synchronous, unit tested)
src/core/Library.*        UI-thread handle + worker thread per library, Online/Offline/Disabled state
src/core/LibraryManager.* all libraries: routing, merged results/tags, USB detection, settings, backups
src/core/DriveWatcher.*   WM_DEVICECHANGE + 5 s polling safety net
src/core/platform.*       Windows bits: volume serial, NTFS file ID, show in Explorer
src/ui/                   MainWindow, FileTableModel, PreviewPane, TagPickDialog, LibraryDialog
tests/test_librarydb.cpp  QtTest unit tests for the database layer
```

Database schema (version 1): `meta`, `files(rel_path, name, size, mtime, file_key, missing)`,
`tags(name)`, `file_tags(file_id, tag_id)` with an index on `(tag_id, file_id)` for fast
multi-tag filtering. Only **tagged** files are stored, so a library stays small however big the disk is.
USB databases use `journal_mode=DELETE` (no `-wal`/`-shm` files) and `synchronous=FULL`.

## First build

You need Qt 6 (6.5 or newer, with the MSVC or MinGW kit) and CMake 3.21+.

**Qt Creator:** open `CMakeLists.txt`, pick a Qt 6 kit, build, run.

**Command line (Visual Studio 2022 + Qt 6.8):**

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_PREFIX_PATH=C:\Qt\6.8.0\msvc2022_64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

**Without installing anything:** copy `ci/github-build.yml` to `.github/workflows/build.yml` and push to GitHub (the
tool that created this project cannot write into `.github`). It builds on Windows,
runs the tests and uploads `TagNavigator-windows.zip` (Qt runtime included, runs from any folder or USB
stick). Push a tag like `v0.1.0` to also publish it as a release. The exe is unsigned, so Windows
SmartScreen shows "More info → Run anyway" the first time.

## Known limits of v0.1 / ideas for next steps

- A tag edit made while a library is offline is refused with a message, not queued for retry.
- An import into the local library keeps absolute paths from the old computer; a "remap path
  prefix" step would make moving between computers smoother.
- Preview is images only. PDF (`QPdfView`), text and video (`QMediaPlayer`) are the next candidates.
- The tag panel is a plain checkbox list: fine for hundreds of tags; tag groups / most-used sorting later.
- Scale: 100k+ tagged files is fine with the current indexes. If filename search gets slow, add an
  SQLite FTS5 table (the schema version in `meta` is there for that migration).
- Image preview and `GetVolumeInformation` run on the UI thread; a very slow USB stick can make
  those briefly sluggish.
