#pragma once

#include "Types.h"

#include <QHash>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QVariant>

namespace tagnav {

// Synchronous access to ONE library database (one SQLite file).
//
// Not thread safe: an instance must be used only from the thread that opened
// it. Library (see Library.h) owns one instance on its own worker thread.
//
// Error convention: functions that take `QString* err` set it to a non-empty
// text on failure. After a failure, ioError() tells whether the cause looks
// like the file/drive went away (so the caller should mark the library offline
// instead of treating it as a normal error).
//
// Path storage:
//   * USB-style library (DB lives in "<root>/.tagnav/"): paths are stored
//     relative to <root>, so the drive letter may change between computers.
//   * Any other library: paths are stored absolute ("C:/Users/me/a.txt").
class LibraryDb {
public:
    // 2: tags.color (tag colours). 3: files.rating, files.note.
    // Older versions are migrated in place by ensureSchema().
    static constexpr int kSchemaVersion = 3;

    explicit LibraryDb(const QString& connectionName);
    ~LibraryDb();
    LibraryDb(const LibraryDb&) = delete;
    LibraryDb& operator=(const LibraryDb&) = delete;

    // "<root>/.tagnav/tags.db" -> "<root>"; empty for any other location.
    static QString rootForDbPath(const QString& dbPath);
    // Trim, drop empty, remove case-insensitive duplicates.
    static QStringList normalizeTags(const QStringList& tags);
    // Opens read-only-ish (no creation) and checks it is a TagNavigator library.
    static bool validate(const QString& dbPath, QString* err);

    // create == false: the file must exist and already be a TagNavigator DB.
    // create == true : creates folders, file and schema if missing. An existing,
    // non-empty file must still be a TagNavigator DB (it is never changed otherwise).
    bool open(const QString& dbPath, bool create, QString* err);
    void close();
    bool isOpen() const { return m_open; }
    bool ioError() const { return m_ioError; }
    const QString& path() const { return m_path; }
    const QString& root() const { return m_root; }

    QString toRel(const QString& absPath) const;  // empty if outside the root
    QString toAbs(const QString& relPath) const;

    bool addTags(const QStringList& absPaths, const QStringList& tags, QString* err);
    bool removeTags(const QList<qint64>& fileIds, const QStringList& tags, QString* err);
    bool removeFiles(const QList<qint64>& fileIds, QString* err);
    // Files were moved or renamed on disk: point each id at its new absolute path
    // (tags stay). A tagged row already at the new path (the file was overwritten)
    // is dropped. New paths outside this library are skipped.
    // Returns the number of rows moved, or -1 on error.
    int relocate(const QList<QPair<qint64, QString>>& moves, QString* err);

    // Renames a tag. If `to` already exists (case-insensitive, other spelling) the
    // two are merged: files keep one tag `to`. A case-only change just respells it.
    // Returns the number of files that had `from` (0 if this library does not
    // have the tag), or -1 on error.
    int renameTag(const QString& from, const QString& to, QString* err);
    // Removes the tag from every file (files left without tags are dropped).
    // Returns the number of files that had it, or -1 on error.
    int deleteTag(const QString& name, QString* err);
    // Sets (or with "" clears) the colour of a tag, "#RRGGBB". Returns the number
    // of tags changed (0 if this library does not have the tag), or -1 on error.
    int setTagColor(const QString& name, const QString& color, QString* err);

    // Star rating (0..5, 0 clears) / note ("" clears) of files. Files not yet in
    // the library are added if they exist on disk (a file with a rating or note
    // is kept even without tags). Returns the number of files changed, or -1.
    int setRating(const QStringList& absPaths, int rating, QString* err);
    int setNote(const QStringList& absPaths, const QString& note, QString* err);

    QList<TagInfo> allTags(QString* err);
    // Files with their tags, in id order, filtered as QueryFilter does.
    QList<FileRecord> query(const QueryParams& params, QString* err);

    // Re-checks every tracked file: sets the missing flag, refreshes size/mtime.
    // Folders with many tracked files are read once instead of file by file, and
    // a missing folder (or drive) costs one check for all files in it.
    // Returns the number of missing files, or -1 on error. changedRows (optional)
    // receives the number of rows that were updated.
    int checkFiles(QString* err, int* changedRows = nullptr);
    // Looks for missing files below `searchDirs` (default: library root) and
    // re-links them: same NTFS file ID, or same name + size + mtime (+-2 s).
    // Returns the number re-linked, or -1 on error.
    int relinkMissing(const QStringList& searchDirs, QString* err);
    // Finds missing files again without asking where to look (run automatically):
    //  1. NTFS file ID: Windows finds the file wherever it went on the same drive.
    //  2. The nearest still existing folder of its old location (subfolders too,
    //     capped): same file ID, same name + size + mtime, or - in the old folder
    //     itself - a single new file with the same size + mtime (a rename).
    // searchFolders=false skips step 2 (cheap repeat runs).
    // Returns the number re-linked, or -1 on error.
    int autoRelink(QString* err, bool searchFolders = true);

    // Readable copy of all tags (used for the automatic backups).
    QJsonObject exportJson(const QString& displayName, QString* err);

private:
    class Transaction;  // rolls back unless committed (see LibraryDb.cpp)
    struct Writer;      // statements to add files and tags, prepared once per call

    QSqlDatabase db() const;
    bool isOurs(QString* err);  // the meta row app='tagnav' exists
    bool ensureSchema(bool create, QString* err);
    bool exec(const QString& sql, QString* err);
    bool prepare(QSqlQuery& q, const QString& sql, QString* err);
    bool fail(const QSqlQuery& q, QString* err);
    void noteError(const QSqlError& e);
    void setErr(QString* err, const QString& text);

    qint64 upsertFile(Writer& w, const QString& rel, qint64 size, qint64 mtime, const QString& key,
                      bool missing, QString* err);
    bool attachTags(Writer& w, qint64 fileId, const QStringList& tags, QString* err);
    // A file is kept while it has a tag, a rating or a note; a tag while a file has it.
    // Only the given files are checked (whole-table scans were slow at scale).
    bool dropOrphanFiles(const QList<qint64>& fileIds, QString* err);
    bool dropUnusedTags(QString* err);
    // Sets one column ("rating" or "note") of the given files, see setRating().
    int setFileValue(const QStringList& absPaths, const char* column, const QVariant& value,
                     QString* err);
    bool wantKey(const QString& absPath);  // does the file's drive keep stable file ids?
    QString keyFor(const QString& absPath);
    qint64 tagId(const QString& name, QString* err);  // 0 = no such tag, -1 = error

    struct Relink {
        qint64 id;
        QString rel;
        qint64 size, mtime;
        QString key;
    };
    bool applyRelinks(const QList<Relink>& relinks, QString* err);

    QString m_conn;
    QString m_path;
    QString m_root;
    bool m_open = false;
    bool m_ioError = false;
    QHash<QString, bool> m_stableIds;  // drive root -> NTFS-like ids available
};

}  // namespace tagnav
