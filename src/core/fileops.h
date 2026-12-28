#pragma once

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

// File operations done the way Windows Explorer does them. On Windows this uses
// the shell's IFileOperation, which brings the native progress window, the
// "file already exists" dialog and the Recycle Bin for free. Elsewhere a plain
// QFile fallback is used (no dialogs) so the core still builds and tests run.
//
// The caller (UI) uses the result to make tags follow the files
// (LibraryManager::pathsMoved / pathsDeleted).
namespace tagnav::platform {

enum class FileOp { Move, Copy, Rename, Recycle, Delete };

struct FileOpResult {
    QList<QPair<QString, QString>> done;  // Move/Copy/Rename: (old path, new path), cleanPath'd
    QStringList deleted;                  // Recycle/Delete: paths that are gone now
    bool aborted = false;                 // user cancelled or skipped something
    QString error;                        // non-empty if the operation could not run
};

// sources: absolute paths (files or folders).
// target : Move/Copy -> destination folder; Rename -> new file name (one source only);
//          Recycle/Delete -> unused.
// parentWindow: native window id for dialogs (QWidget::winId()), may be 0.
FileOpResult fileOperation(FileOp op, const QStringList& sources, const QString& target,
                           quintptr parentWindow);

// Moves each item to an exact path (folder + name). Used to undo a move or rename.
// Missing target folders are created.
FileOpResult moveToPaths(const QList<QPair<QString, QString>>& fromTo, quintptr parentWindow);

// Puts items back from the Recycle Bin to the paths they were deleted from (the
// newest entry wins). done: (Recycle Bin location, restored path).
// Not available on other OSes (returns an error).
FileOpResult restoreFromRecycleBin(const QStringList& originalPaths, quintptr parentWindow);

// Shows the Windows "How do you want to open this file?" dialog and opens the
// file with the chosen app. Returns false if it could not be shown (or on other OSes).
bool openWithDialog(const QString& path, quintptr parentWindow);

// Explorer's "Send to" folder of this user ("" if there is none, e.g. not Windows).
QString sendToFolder();
// Creates (or replaces) a shortcut .lnk to `target`. Sets err on failure.
bool createShortcut(const QString& lnkPath, const QString& target, const QString& description,
                    QString* err);
// Allows another running process to bring its window to the front (call before
// handing work to the already running instance).
void allowOtherToForeground();

}  // namespace tagnav::platform
