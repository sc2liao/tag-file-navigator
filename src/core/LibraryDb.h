#pragma once

#include "Types.h"

#include <QHash>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>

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
    static constexpr int kSchemaVersion = 1;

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
    // create == true : creates folders, file and schema if missing.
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

    QList<TagInfo> allTags(QString* err);
    QList<FileRecord> query(const QueryParams& params, QString* err);

    // Re-checks every tracked file: sets the missing flag, refreshes size/mtime.
    // Returns the number of missing files, or -1 on error.
    int checkFiles(QString* err);
    // Looks for missing files below `searchDirs` (default: library root) and
    // re-links them: same NTFS file ID, or same name + size + mtime (+-2 s).
    // Returns the number re-linked, or -1 on error.
    int relinkMissing(const QStringList& searchDirs, QString* err);

    QJsonObject exportJson(const QString& displayName, QString* err);
    // Merges the export into this library. Returns files imported, -1 on error.
    int importJson(const QJsonObject& doc, QString* err);

private:
    QSqlDatabase db() const;
    bool ensureSchema(bool create, QString* err);
    bool exec(const QString& sql, QString* err);
    bool fail(const QSqlQuery& q, QString* err);
    void noteError(const QSqlError& e);
    void setErr(QString* err, const QString& text);

    qint64 upsertFile(const QString& rel, qint64 size, qint64 mtime, const QString& key,
                      bool missing, QString* err);
    bool attachTags(qint64 fileId, const QStringList& tags, QHash<QString, qint64>& cache,
                    QString* err);
    bool cleanupOrphans(QString* err);
    QString keyFor(const QString& absPath);

    QString m_conn;
    QString m_path;
    QString m_root;
    bool m_open = false;
    bool m_ioError = false;
    QHash<QString, bool> m_stableIds;  // drive root -> NTFS-like ids available
};

}  // namespace tagnav
