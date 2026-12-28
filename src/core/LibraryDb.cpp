#include "LibraryDb.h"

#include "QueryFilter.h"
#include "pathutil.h"
#include "platform.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include <QPair>
#include <QSet>
#include <QSqlError>
#include <QUuid>
#include <QVariant>
#include <QVarLengthArray>

#include <algorithm>
#include <functional>

namespace tagnav {

namespace {

// SQLite primary result codes that mean "the storage is gone or unusable".
bool isStorageErrorCode(int code) {
    switch (code & 0xFF) {
    case 8:   // SQLITE_READONLY
    case 10:  // SQLITE_IOERR
    case 11:  // SQLITE_CORRUPT
    case 13:  // SQLITE_FULL
    case 14:  // SQLITE_CANTOPEN
    case 26:  // SQLITE_NOTADB
        return true;
    default:
        return false;
    }
}

QVariant nullableText(const QString& s) {
    return s.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(s);
}

// Empty (no colour) or "#RRGGBB".
bool isValidColor(const QString& c) {
    if (c.isEmpty())
        return true;
    if (c.size() != 7 || c.at(0) != QLatin1Char('#'))
        return false;
    for (int i = 1; i < 7; ++i) {
        const QChar h = c.at(i);
        const bool hex = (h >= QLatin1Char('0') && h <= QLatin1Char('9')) ||
                         (h >= QLatin1Char('a') && h <= QLatin1Char('f')) ||
                         (h >= QLatin1Char('A') && h <= QLatin1Char('F'));
        if (!hex)
            return false;
    }
    return true;
}

// "a/b/c.txt" -> "c.txt"
QString fileNameOf(const QString& path) {
    return path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
}

// "C:/", "/" or "//server/share": where walking up the folder tree stops.
bool isVolumeRoot(const QString& dir) {
    if (dir == QLatin1String("/"))
        return true;
    if (dir.size() == 3 && dir.at(1) == QLatin1Char(':') && dir.at(2) == QLatin1Char('/'))
        return true;
    if (dir.startsWith(QLatin1String("//"))) {
        const qsizetype server = dir.indexOf(QLatin1Char('/'), 2);
        return server > 2 && dir.indexOf(QLatin1Char('/'), server + 1) < 0;
    }
    return false;
}

// What checkFiles needs to know about one tracked file.
struct DiskState {
    bool exists = false;
    qint64 size = 0;
    qint64 mtime = 0;
};

// Looks up many files at once, folder by folder. A folder that is gone - or a
// whole drive or network share - costs one check instead of one per file, and a
// folder holding many of the files is read once instead of asking for each file.
QList<DiskState> statMany(const QStringList& paths) {
    constexpr int kListFrom = 8;  // tracked files in one folder before it is read as a whole
    QList<DiskState> out(paths.size());
    QHash<QString, QList<int>> byDir;
    for (int i = 0; i < paths.size(); ++i)
        byDir[parentPath(paths.at(i))].append(i);

    QHash<QString, bool> known;  // folder -> exists (also filled for parent folders)
    std::function<bool(const QString&)> dirExists = [&](const QString& dir) -> bool {
        const auto k = known.constFind(dir);
        if (k != known.constEnd())
            return k.value();
        bool ok = true;
        if (!isVolumeRoot(dir)) {
            const QString up = parentPath(dir);
            if (!up.isEmpty() && up != dir)
                ok = dirExists(up);  // below a missing folder everything is missing
        }
        if (ok)
            ok = QFileInfo(dir).isDir();
        known.insert(dir, ok);
        return ok;
    };
    // Only what is already known, without touching the disk.
    auto knownMissing = [&](QString dir) -> bool {
        for (;;) {
            const auto k = known.constFind(dir);
            if (k != known.constEnd())
                return !k.value();
            if (isVolumeRoot(dir))
                return false;
            const QString up = parentPath(dir);
            if (up.isEmpty() || up == dir)
                return false;
            dir = up;
        }
    };
    auto statOne = [&](int i) {
        const QFileInfo fi(paths.at(i));
        if (fi.isFile())
            out[i] = {true, fi.size(), fi.lastModified().toSecsSinceEpoch()};
    };

    for (auto it = byDir.constBegin(); it != byDir.constEnd(); ++it) {
        const QString& dir = it.key();
        const QList<int>& rows = it.value();
        if (dir.isEmpty() || knownMissing(dir))
            continue;  // stays "missing"
        if (rows.size() < kListFrom) {
            bool anyMissing = false;
            for (int i : rows) {
                statOne(i);
                anyMissing = anyMissing || !out.at(i).exists;
            }
            if (anyMissing)
                dirExists(dir);  // remember a missing folder for the files that follow
            continue;
        }
        if (!dirExists(dir))
            continue;
        QHash<QString, int> wanted;  // lower-case file name -> index
        bool sameName = false;
        for (int i : rows) {
            const QString name = lowerCase(fileNameOf(paths.at(i)));
            sameName = sameName || wanted.contains(name);
            wanted.insert(name, i);
        }
        bool complete = !sameName;  // two rows with one name (case-sensitive folder): stat them
        int found = 0;
        if (complete) {
            // Stop early in a big folder with only a few of its files tracked.
            const int budget = 4 * static_cast<int>(rows.size()) + 64;
            int seen = 0;
            QDirIterator di(dir, QDir::Files | QDir::Hidden | QDir::System);
            while (di.hasNext() && found < wanted.size()) {
                if (++seen > budget) {
                    complete = false;
                    break;
                }
                di.next();
                const QFileInfo fi = di.fileInfo();
                const auto w = wanted.constFind(lowerCase(fi.fileName()));
                if (w == wanted.constEnd() || !fi.isFile())
                    continue;
                out[w.value()] = {true, fi.size(), fi.lastModified().toSecsSinceEpoch()};
                ++found;
            }
        }
        if (!complete)
            for (int i : rows)
                if (!out.at(i).exists)
                    statOne(i);
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// basics
// ---------------------------------------------------------------------------

LibraryDb::LibraryDb(const QString& connectionName) : m_conn(connectionName) {}

LibraryDb::~LibraryDb() {
    close();
}

QString LibraryDb::rootForDbPath(const QString& dbPath) {
    QString dir = QDir::cleanPath(QFileInfo(dbPath).absolutePath());
    const QLatin1String suffix("/.tagnav");
    if (!dir.endsWith(suffix, Qt::CaseInsensitive))
        return QString();
    dir.chop(suffix.size());
    if (dir.isEmpty())
        return QStringLiteral("/");
    if (dir.size() == 2 && dir.at(1) == QLatin1Char(':'))
        dir += QLatin1Char('/');
    return dir;
}

QStringList LibraryDb::normalizeTags(const QStringList& tags) {
    QStringList out;
    QSet<QString> seen;
    for (const QString& t : tags) {
        const QString name = t.simplified();
        if (name.isEmpty())
            continue;
        const QString key = name.toLower();
        if (seen.contains(key))
            continue;
        seen.insert(key);
        out << name;
    }
    return out;
}

bool LibraryDb::validate(const QString& dbPath, QString* err) {
    LibraryDb tmp(QStringLiteral("tagnav_validate_") +
                  QUuid::createUuid().toString(QUuid::Id128));
    return tmp.open(dbPath, false, err);
}

QSqlDatabase LibraryDb::db() const {
    return QSqlDatabase::database(m_conn, false);
}

void LibraryDb::setErr(QString* err, const QString& text) {
    if (err)
        *err = text.isEmpty() ? QStringLiteral("Database error") : text;
}

void LibraryDb::noteError(const QSqlError& e) {
    bool ok = false;
    const int code = e.nativeErrorCode().toInt(&ok);
    if (ok && isStorageErrorCode(code))
        m_ioError = true;
    if (!m_path.isEmpty() && !QFileInfo::exists(m_path))
        m_ioError = true;
}

bool LibraryDb::fail(const QSqlQuery& q, QString* err) {
    noteError(q.lastError());
    setErr(err, q.lastError().text());
    return false;
}

bool LibraryDb::exec(const QString& sql, QString* err) {
    QSqlQuery q(db());
    if (!q.exec(sql))
        return fail(q, err);
    return true;
}

bool LibraryDb::prepare(QSqlQuery& q, const QString& sql, QString* err) {
    if (q.prepare(sql))
        return true;
    return fail(q, err);
}

// Begins a transaction and rolls it back when it goes out of scope without a
// successful commit(). If it could not be started, ok() is false and err is set.
class LibraryDb::Transaction {
public:
    Transaction(LibraryDb& owner, QString* err) : m_owner(owner), m_err(err) {
        QSqlDatabase d = owner.db();
        m_active = d.transaction();
        if (!m_active) {
            owner.noteError(d.lastError());
            owner.setErr(err, d.lastError().text());
        }
    }
    ~Transaction() {
        if (m_active)
            m_owner.db().rollback();
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    bool ok() const { return m_active; }
    bool commit() {
        QSqlDatabase d = m_owner.db();
        if (!d.commit()) {
            m_owner.noteError(d.lastError());
            m_owner.setErr(m_err, d.lastError().text());
            return false;  // still active: the destructor rolls back
        }
        m_active = false;
        return true;
    }

private:
    LibraryDb& m_owner;
    QString* m_err;
    bool m_active = false;
};

// Preparing these once per call instead of once per file made tagging thousands
// of files several times faster.
struct LibraryDb::Writer {
    explicit Writer(const QSqlDatabase& d) : upsert(d), fileId(d), insTag(d), selTag(d), link(d) {}

    bool prepare(LibraryDb& owner, QString* err) {
        return owner.prepare(upsert,
                             QStringLiteral("INSERT INTO files(rel_path, name, size, mtime, file_key, missing) "
                                            "VALUES(?,?,?,?,?,?) ON CONFLICT(rel_path) DO UPDATE SET "
                                            "size=excluded.size, mtime=excluded.mtime, "
                                            "file_key=COALESCE(excluded.file_key, files.file_key), "
                                            "missing=excluded.missing"),
                             err) &&
               owner.prepare(fileId, QStringLiteral("SELECT id FROM files WHERE rel_path=?"), err) &&
               owner.prepare(insTag, QStringLiteral("INSERT OR IGNORE INTO tags(name) VALUES(?)"), err) &&
               owner.prepare(selTag, QStringLiteral("SELECT id FROM tags WHERE name=?"), err) &&
               owner.prepare(link,
                             QStringLiteral("INSERT OR IGNORE INTO file_tags(file_id, tag_id) VALUES(?,?)"),
                             err);
    }

    QSqlQuery upsert, fileId, insTag, selTag, link;
    QHash<QString, qint64> tagIds;  // lower-case tag name -> id, filled as tags are used
};

bool LibraryDb::open(const QString& dbPath, bool create, QString* err) {
    close();
    m_ioError = false;
    m_path = QDir::cleanPath(dbPath);
    m_root = rootForDbPath(m_path);
    m_stableIds.clear();

    const QFileInfo fi(m_path);
    if (!fi.exists() && !create) {
        m_ioError = true;
        setErr(err, QStringLiteral("Database file not found: %1").arg(m_path));
        return false;
    }
    // "create" only fills a new or empty file. Anything else must already be one
    // of ours: never add tables to (or otherwise change) someone else's database.
    const bool isNew = !fi.exists() || fi.size() == 0;
    if (create && isNew && !QDir().mkpath(fi.absolutePath())) {
        m_ioError = true;
        setErr(err, QStringLiteral("Cannot create folder: %1").arg(fi.absolutePath()));
        return false;
    }

    {
        QSqlDatabase d = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_conn);
        d.setDatabaseName(m_path);
        d.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=3000"));
        if (!d.open()) {
            noteError(d.lastError());
            setErr(err, d.lastError().text());
            d = QSqlDatabase();
            QSqlDatabase::removeDatabase(m_conn);
            return false;
        }
    }

    // Checked before the PRAGMAs below: the journal mode is stored in the file.
    if (!isNew && !isOurs(err)) {
        const bool io = m_ioError;
        close();
        m_ioError = io;
        return false;
    }

    // DELETE journal instead of WAL: no -wal/-shm side files and safer if a USB
    // drive is pulled out. synchronous=FULL so a commit really reaches the disk.
    QString ignored;
    exec(QStringLiteral("PRAGMA journal_mode=DELETE"), &ignored);
    exec(QStringLiteral("PRAGMA synchronous=FULL"), &ignored);
    exec(QStringLiteral("PRAGMA foreign_keys=ON"), &ignored);

    if (!ensureSchema(create && isNew, err)) {
        const bool io = m_ioError;
        close();
        m_ioError = io;
        return false;
    }
    m_open = true;
    return true;
}

void LibraryDb::close() {
    m_open = false;
    if (QSqlDatabase::contains(m_conn)) {
        {
            QSqlDatabase d = QSqlDatabase::database(m_conn, false);
            if (d.isOpen())
                d.close();
        }
        QSqlDatabase::removeDatabase(m_conn);
    }
}

bool LibraryDb::isOurs(QString* err) {
    QSqlQuery q(db());
    if (!q.exec(QStringLiteral("SELECT value FROM meta WHERE key='app'")) || !q.next() ||
        q.value(0).toString() != QLatin1String("tagnav")) {
        if (q.lastError().isValid())
            noteError(q.lastError());
        // "no such table" is not a storage error: the file simply is not ours.
        setErr(err, QStringLiteral("This file is not a Tag Navigator library."));
        return false;
    }
    return true;
}

bool LibraryDb::ensureSchema(bool create, QString* err) {
    if (create) {
        const QStringList ddl = {
            QStringLiteral("CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT)"),
            QStringLiteral("CREATE TABLE IF NOT EXISTS files("
                           " id INTEGER PRIMARY KEY AUTOINCREMENT,"
                           " rel_path TEXT NOT NULL UNIQUE COLLATE NOCASE,"
                           " name TEXT NOT NULL,"
                           " size INTEGER NOT NULL DEFAULT 0,"
                           " mtime INTEGER NOT NULL DEFAULT 0,"
                           " file_key TEXT,"
                           " missing INTEGER NOT NULL DEFAULT 0,"
                           " rating INTEGER NOT NULL DEFAULT 0,"
                           " note TEXT NOT NULL DEFAULT '')"),
            QStringLiteral("CREATE INDEX IF NOT EXISTS idx_files_name ON files(name COLLATE NOCASE)"),
            QStringLiteral("CREATE TABLE IF NOT EXISTS tags("
                           " id INTEGER PRIMARY KEY AUTOINCREMENT,"
                           " name TEXT NOT NULL UNIQUE COLLATE NOCASE,"
                           " color TEXT NOT NULL DEFAULT '')"),
            QStringLiteral("CREATE TABLE IF NOT EXISTS file_tags("
                           " file_id INTEGER NOT NULL REFERENCES files(id) ON DELETE CASCADE,"
                           " tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,"
                           " PRIMARY KEY(file_id, tag_id)) WITHOUT ROWID"),
            QStringLiteral("CREATE INDEX IF NOT EXISTS idx_ft_tag ON file_tags(tag_id, file_id)"),
        };
        for (const QString& s : ddl)
            if (!exec(s, err))
                return false;

        QSqlQuery q(db());
        q.prepare(QStringLiteral("INSERT OR IGNORE INTO meta(key, value) VALUES(?, ?)"));
        const QList<QPair<QString, QString>> rows = {
            {QStringLiteral("app"), QStringLiteral("tagnav")},
            {QStringLiteral("schema_version"), QString::number(kSchemaVersion)},
            {QStringLiteral("library_uid"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
        };
        for (const auto& r : rows) {
            q.addBindValue(r.first);
            q.addBindValue(r.second);
            if (!q.exec())
                return fail(q, err);
        }
    }

    QSqlQuery v(db());
    if (!v.exec(QStringLiteral("SELECT value FROM meta WHERE key='schema_version'")) || !v.next()) {
        setErr(err, QStringLiteral("Library has no schema version."));
        return false;
    }
    const int version = v.value(0).toInt();
    if (version > kSchemaVersion) {
        setErr(err, QStringLiteral("Library was created by a newer version of Tag Navigator."));
        return false;
    }
    // Upgrades, keyed on the version. Each one is a single short transaction.
    if (version < 2) {
        Transaction tx(*this, err);
        if (!tx.ok() ||
            !exec(QStringLiteral("ALTER TABLE tags ADD COLUMN color TEXT NOT NULL DEFAULT ''"), err) ||
            !exec(QStringLiteral("UPDATE meta SET value='2' WHERE key='schema_version'"), err) ||
            !tx.commit())
            return false;
    }
    if (version < 3) {
        Transaction tx(*this, err);
        if (!tx.ok() ||
            !exec(QStringLiteral("ALTER TABLE files ADD COLUMN rating INTEGER NOT NULL DEFAULT 0"), err) ||
            !exec(QStringLiteral("ALTER TABLE files ADD COLUMN note TEXT NOT NULL DEFAULT ''"), err) ||
            !exec(QStringLiteral("UPDATE meta SET value='3' WHERE key='schema_version'"), err) ||
            !tx.commit())
            return false;
    }
    // Future upgrades (e.g. an FTS5 table) go here as "if (version < 4) ...".
    return true;
}

QString LibraryDb::toRel(const QString& absPath) const {
    const QString a = QDir::cleanPath(absPath);
    if (m_root.isEmpty())
        return a;
    if (!pathIsUnder(a, m_root))
        return QString();
    QString rel = a.mid(m_root.size());
    while (rel.startsWith(QLatin1Char('/')))
        rel.remove(0, 1);
    return rel;
}

QString LibraryDb::toAbs(const QString& relPath) const {
    if (m_root.isEmpty())
        return relPath;
    // rel_path is stored clean (see toRel), so no cleanPath per row is needed.
    return m_root.endsWith(QLatin1Char('/')) ? m_root + relPath : m_root + QLatin1Char('/') + relPath;
}

bool LibraryDb::wantKey(const QString& absPath) {
    const QString drive = platform::driveRootOf(absPath);
    if (drive.isEmpty())
        return false;
    auto it = m_stableIds.find(drive);
    if (it == m_stableIds.end())
        it = m_stableIds.insert(drive, platform::hasStableFileIds(drive));
    return it.value();
}

QString LibraryDb::keyFor(const QString& absPath) {
    return wantKey(absPath) ? platform::fileKey(absPath) : QString();
}

// ---------------------------------------------------------------------------
// writing
// ---------------------------------------------------------------------------

qint64 LibraryDb::upsertFile(Writer& w, const QString& rel, qint64 size, qint64 mtime,
                             const QString& key, bool missing, QString* err) {
    w.upsert.addBindValue(rel);
    w.upsert.addBindValue(fileNameOf(rel));
    w.upsert.addBindValue(size);
    w.upsert.addBindValue(mtime);
    w.upsert.addBindValue(nullableText(key));
    w.upsert.addBindValue(missing ? 1 : 0);
    if (!w.upsert.exec()) {
        fail(w.upsert, err);
        return -1;
    }
    w.fileId.addBindValue(rel);
    if (!w.fileId.exec() || !w.fileId.next()) {
        fail(w.fileId, err);
        return -1;
    }
    const qint64 id = w.fileId.value(0).toLongLong();
    w.fileId.finish();
    return id;
}

bool LibraryDb::attachTags(Writer& w, qint64 fileId, const QStringList& tags, QString* err) {
    for (const QString& tag : tags) {
        const QString key = tag.toLower();
        qint64 id = w.tagIds.value(key, 0);
        if (id == 0) {
            w.insTag.addBindValue(tag);
            if (!w.insTag.exec())
                return fail(w.insTag, err);
            w.selTag.addBindValue(tag);
            if (!w.selTag.exec() || !w.selTag.next())
                return fail(w.selTag, err);
            id = w.selTag.value(0).toLongLong();
            w.selTag.finish();
            w.tagIds.insert(key, id);
        }
        w.link.addBindValue(fileId);
        w.link.addBindValue(id);
        if (!w.link.exec())
            return fail(w.link, err);
    }
    return true;
}

bool LibraryDb::dropOrphanFiles(const QList<qint64>& fileIds, QString* err) {
    if (fileIds.isEmpty())
        return true;
    QSqlQuery q(db());
    if (!prepare(q, QStringLiteral("DELETE FROM files WHERE id=? AND rating=0 AND note='' AND "
                                   "NOT EXISTS (SELECT 1 FROM file_tags WHERE file_id=files.id)"),
                 err))
        return false;
    for (qint64 id : fileIds) {
        q.addBindValue(id);
        if (!q.exec())
            return fail(q, err);
    }
    return true;
}

bool LibraryDb::dropUnusedTags(QString* err) {
    return exec(QStringLiteral("DELETE FROM tags WHERE NOT EXISTS "
                               "(SELECT 1 FROM file_tags WHERE tag_id=tags.id)"),
                err);
}

bool LibraryDb::addTags(const QStringList& absPaths, const QStringList& tagsIn, QString* err) {
    const QStringList tags = normalizeTags(tagsIn);
    if (tags.isEmpty()) {
        setErr(err, QStringLiteral("No tags given."));
        return false;
    }
    Transaction tx(*this, err);
    if (!tx.ok())
        return false;
    Writer w(db());
    if (!w.prepare(*this, err))
        return false;
    for (const QString& abs : absPaths) {
        const QString rel = toRel(abs);
        platform::FileStat st;
        if (rel.isEmpty() || !platform::statFile(abs, wantKey(abs), &st))
            continue;  // outside this library or not a regular file
        const qint64 id = upsertFile(w, rel, st.size, st.mtime, st.key, false, err);
        if (id < 0 || !attachTags(w, id, tags, err))
            return false;
    }
    return tx.commit();
}

bool LibraryDb::removeTags(const QList<qint64>& fileIds, const QStringList& tagsIn, QString* err) {
    const QStringList tags = normalizeTags(tagsIn);
    Transaction tx(*this, err);
    if (!tx.ok())
        return false;
    QSqlQuery q(db());
    if (!prepare(q, QStringLiteral("DELETE FROM file_tags WHERE file_id=? AND "
                                   "tag_id IN (SELECT id FROM tags WHERE name=?)"),
                 err))
        return false;
    for (qint64 id : fileIds) {
        for (const QString& t : tags) {
            q.addBindValue(id);
            q.addBindValue(t);
            if (!q.exec())
                return fail(q, err);
        }
    }
    return dropOrphanFiles(fileIds, err) && dropUnusedTags(err) && tx.commit();
}

bool LibraryDb::removeFiles(const QList<qint64>& fileIds, QString* err) {
    Transaction tx(*this, err);
    if (!tx.ok())
        return false;
    QSqlQuery q(db());
    if (!prepare(q, QStringLiteral("DELETE FROM files WHERE id=?"), err))
        return false;
    for (qint64 id : fileIds) {
        q.addBindValue(id);
        if (!q.exec())
            return fail(q, err);
    }
    return dropUnusedTags(err) && tx.commit();
}

int LibraryDb::relocate(const QList<QPair<qint64, QString>>& moves, QString* err) {
    Transaction tx(*this, err);
    if (!tx.ok())
        return -1;
    QSqlQuery drop(db()), up(db());
    if (!prepare(drop, QStringLiteral("DELETE FROM files WHERE rel_path=? AND id<>?"), err) ||
        !prepare(up, QStringLiteral("UPDATE files SET rel_path=?, name=?, size=?, mtime=?, "
                                    "file_key=COALESCE(?, file_key), missing=? WHERE id=?"),
                 err))
        return -1;
    int count = 0;
    for (const auto& m : moves) {
        const QString abs = QDir::cleanPath(m.second);
        const QString rel = toRel(abs);
        if (rel.isEmpty())
            continue;  // outside this library: the caller moves it to another library
        platform::FileStat st;
        const bool isFile = platform::statFile(abs, wantKey(abs), &st);
        drop.addBindValue(rel);
        drop.addBindValue(m.first);
        if (!drop.exec()) {
            fail(drop, err);
            return -1;
        }
        up.addBindValue(rel);
        up.addBindValue(fileNameOf(rel));
        up.addBindValue(isFile ? st.size : qint64(0));
        up.addBindValue(isFile ? st.mtime : qint64(0));
        up.addBindValue(nullableText(isFile ? st.key : QString()));
        up.addBindValue(isFile ? 0 : 1);
        up.addBindValue(m.first);
        if (!up.exec()) {
            fail(up, err);
            return -1;
        }
        count += up.numRowsAffected() > 0 ? 1 : 0;
    }
    // A row that was overwritten above may have held the last use of a tag.
    if (!dropUnusedTags(err) || !tx.commit())
        return -1;
    return count;
}

int LibraryDb::setRating(const QStringList& absPaths, int rating, QString* err) {
    if (rating < 0 || rating > 5) {
        setErr(err, QStringLiteral("Rating must be 0 to 5."));
        return -1;
    }
    return setFileValue(absPaths, "rating", rating, err);
}

int LibraryDb::setNote(const QStringList& absPaths, const QString& note, QString* err) {
    return setFileValue(absPaths, "note", note.trimmed(), err);
}

int LibraryDb::setFileValue(const QStringList& absPaths, const char* column, const QVariant& value,
                            QString* err) {
    // Rating 0 or an empty note clears the value. (A note that is just "0" is a note.)
    const bool clearing =
        qstrcmp(column, "rating") == 0 ? value.toInt() == 0 : value.toString().isEmpty();
    Transaction tx(*this, err);
    if (!tx.ok())
        return -1;
    Writer w(db());
    if (!clearing && !w.prepare(*this, err))
        return -1;
    QSqlQuery up(db()), drop(db());
    if (!prepare(up, QStringLiteral("UPDATE files SET %1=? WHERE rel_path=? AND %1 IS NOT ?")
                         .arg(QLatin1String(column)),
                 err))
        return -1;
    // A cleared file without tags and without the other value is not kept.
    if (clearing && !prepare(drop, QStringLiteral("DELETE FROM files WHERE rel_path=? AND rating=0 AND "
                                                  "note='' AND NOT EXISTS (SELECT 1 FROM file_tags "
                                                  "WHERE file_id=files.id)"),
                             err))
        return -1;
    int count = 0;
    for (const QString& abs : absPaths) {
        const QString rel = toRel(QDir::cleanPath(abs));
        if (rel.isEmpty())
            continue;  // outside this library
        platform::FileStat st;
        if (!clearing && platform::statFile(abs, wantKey(abs), &st)) {
            // Make sure there is a row (an untracked file gets one).
            if (upsertFile(w, rel, st.size, st.mtime, st.key, false, err) < 0)
                return -1;
        }
        up.addBindValue(value);
        up.addBindValue(rel);
        up.addBindValue(value);
        if (!up.exec()) {
            fail(up, err);
            return -1;
        }
        count += up.numRowsAffected() > 0 ? 1 : 0;
        if (clearing) {
            drop.addBindValue(rel);
            if (!drop.exec()) {
                fail(drop, err);
                return -1;
            }
        }
    }
    return tx.commit() ? count : -1;
}

// ---------------------------------------------------------------------------
// tag management
// ---------------------------------------------------------------------------

qint64 LibraryDb::tagId(const QString& name, QString* err) {
    QSqlQuery q(db());
    q.prepare(QStringLiteral("SELECT id FROM tags WHERE name=?"));
    q.addBindValue(name);
    if (!q.exec()) {
        fail(q, err);
        return -1;
    }
    return q.next() ? q.value(0).toLongLong() : 0;
}

int LibraryDb::renameTag(const QString& fromIn, const QString& toIn, QString* err) {
    const QString from = fromIn.simplified();
    const QStringList toList = normalizeTags({toIn});
    if (from.isEmpty() || toList.isEmpty()) {
        setErr(err, QStringLiteral("Tag name is empty."));
        return -1;
    }
    const QString to = toList.first();
    Transaction tx(*this, err);
    if (!tx.ok())
        return -1;
    auto abort = [&](const QSqlQuery& q) {
        fail(q, err);
        return -1;
    };

    const qint64 fromId = tagId(from, err);
    if (fromId <= 0)
        return fromId == 0 ? 0 : -1;  // not in this library: nothing to do
    QSqlQuery cnt(db());
    cnt.prepare(QStringLiteral("SELECT COUNT(*) FROM file_tags WHERE tag_id=?"));
    cnt.addBindValue(fromId);
    if (!cnt.exec() || !cnt.next())
        return abort(cnt);
    const int files = cnt.value(0).toInt();
    cnt.finish();

    const qint64 toId = tagId(to, err);
    if (toId < 0)
        return -1;
    if (toId == 0 || toId == fromId) {
        // New name, or the same tag spelled differently: just rename it.
        QSqlQuery up(db());
        up.prepare(QStringLiteral("UPDATE tags SET name=? WHERE id=?"));
        up.addBindValue(to);
        up.addBindValue(fromId);
        if (!up.exec())
            return abort(up);
    } else {
        // Merge into the existing tag, then drop the old one (its links cascade).
        QSqlQuery move(db()), drop(db()), adopt(db());
        move.prepare(QStringLiteral("INSERT OR IGNORE INTO file_tags(file_id, tag_id) "
                                    "SELECT file_id, ? FROM file_tags WHERE tag_id=?"));
        move.addBindValue(toId);
        move.addBindValue(fromId);
        if (!move.exec())
            return abort(move);
        // The surviving tag keeps its colour; if it has none, it takes the old one's.
        adopt.prepare(QStringLiteral("UPDATE tags SET color=(SELECT color FROM tags WHERE id=?) "
                                     "WHERE id=? AND color=''"));
        adopt.addBindValue(fromId);
        adopt.addBindValue(toId);
        if (!adopt.exec())
            return abort(adopt);
        drop.prepare(QStringLiteral("DELETE FROM tags WHERE id=?"));
        drop.addBindValue(fromId);
        if (!drop.exec())
            return abort(drop);
    }
    return tx.commit() ? files : -1;
}

int LibraryDb::setTagColor(const QString& nameIn, const QString& colorIn, QString* err) {
    const QString name = nameIn.simplified();
    const QString color = colorIn.trimmed();
    if (!isValidColor(color)) {
        setErr(err, QStringLiteral("A tag colour must look like #RRGGBB."));
        return -1;
    }
    QSqlQuery q(db());
    q.prepare(QStringLiteral("UPDATE tags SET color=? WHERE name=?"));  // name is NOCASE
    q.addBindValue(color);
    q.addBindValue(name);
    if (!q.exec()) {
        fail(q, err);
        return -1;
    }
    return q.numRowsAffected();
}

int LibraryDb::deleteTag(const QString& nameIn, QString* err) {
    const QString name = nameIn.simplified();
    Transaction tx(*this, err);
    if (!tx.ok())
        return -1;
    const qint64 id = tagId(name, err);
    if (id <= 0)
        return id == 0 ? 0 : -1;
    // The files that have the tag: those left with nothing to keep are dropped below.
    QList<qint64> files;
    QSqlQuery sel(db()), drop(db());
    sel.setForwardOnly(true);
    sel.prepare(QStringLiteral("SELECT file_id FROM file_tags WHERE tag_id=?"));
    sel.addBindValue(id);
    if (!sel.exec()) {
        fail(sel, err);
        return -1;
    }
    while (sel.next())
        files << sel.value(0).toLongLong();
    if (sel.lastError().isValid()) {
        fail(sel, err);
        return -1;
    }
    drop.prepare(QStringLiteral("DELETE FROM tags WHERE id=?"));
    drop.addBindValue(id);
    if (!drop.exec()) {
        fail(drop, err);
        return -1;
    }
    if (!dropOrphanFiles(files, err) || !tx.commit())
        return -1;
    return static_cast<int>(files.size());
}

// ---------------------------------------------------------------------------
// reading
// ---------------------------------------------------------------------------

QList<TagInfo> LibraryDb::allTags(QString* err) {
    QList<TagInfo> out;
    QSqlQuery q(db());
    if (!q.exec(QStringLiteral("SELECT t.name, COUNT(ft.file_id), t.color FROM tags t "
                               "LEFT JOIN file_tags ft ON ft.tag_id = t.id "
                               "GROUP BY t.id ORDER BY t.name COLLATE NOCASE"))) {
        fail(q, err);
        return out;
    }
    while (q.next())
        out.append({q.value(0).toString(), q.value(1).toInt(), q.value(2).toString()});
    return out;
}

QList<FileRecord> LibraryDb::query(const QueryParams& p, QString* err) {
    // Three plain reads joined here. Much cheaper than collecting the tags of
    // each file with a sub-select; the search itself is done in memory.
    QList<FileRecord> out;
    QStringList tagNames;       // sorted like QStringList::sort(Qt::CaseInsensitive)
    QHash<qint64, int> tagRank; // tag id -> index into tagNames
    {
        QSqlQuery t(db());
        t.setForwardOnly(true);
        if (!t.exec(QStringLiteral("SELECT id, name FROM tags"))) {
            fail(t, err);
            return out;
        }
        QList<QPair<QString, qint64>> tags;
        while (t.next())
            tags.append({t.value(1).toString(), t.value(0).toLongLong()});
        if (t.lastError().isValid()) {
            fail(t, err);
            return out;
        }
        std::sort(tags.begin(), tags.end(), [](const auto& a, const auto& b) {
            return a.first.compare(b.first, Qt::CaseInsensitive) < 0;
        });
        for (const auto& tag : std::as_const(tags)) {
            tagRank.insert(tag.second, static_cast<int>(tagNames.size()));
            tagNames << tag.first;
        }
    }

    // Both in file id order (file_tags is stored in that order), merged as we go.
    QSqlQuery links(db()), f(db());
    links.setForwardOnly(true);
    f.setForwardOnly(true);
    if (!links.exec(QStringLiteral("SELECT file_id, tag_id FROM file_tags ORDER BY file_id"))) {
        fail(links, err);
        return out;
    }
    if (!f.exec(QStringLiteral("SELECT id, rel_path, name, size, mtime, missing, rating, note "
                               "FROM files ORDER BY id"))) {
        fail(f, err);
        return out;
    }
    const QueryFilter filter(p);
    bool more = links.next();
    qint64 linkFile = more ? links.value(0).toLongLong() : 0;
    QVarLengthArray<int, 16> ranks;
    while (f.next()) {
        const qint64 id = f.value(0).toLongLong();
        ranks.clear();
        while (more && linkFile <= id) {
            if (linkFile == id) {
                const auto r = tagRank.constFind(links.value(1).toLongLong());
                if (r != tagRank.constEnd())
                    ranks.append(r.value());
            }
            more = links.next();
            linkFile = more ? links.value(0).toLongLong() : 0;
        }
        std::sort(ranks.begin(), ranks.end());

        FileRecord r;
        r.id = id;
        r.relPath = f.value(1).toString();
        r.absPath = toAbs(r.relPath);
        r.name = f.value(2).toString();
        r.size = f.value(3).toLongLong();
        r.mtime = f.value(4).toLongLong();
        r.missing = f.value(5).toInt() != 0;
        r.rating = f.value(6).toInt();
        r.note = f.value(7).toString();
        r.tags.reserve(ranks.size());
        for (int k : ranks)
            r.tags << tagNames.at(k);
        if (filter.matches(r))
            out.append(std::move(r));
    }
    if (f.lastError().isValid() || links.lastError().isValid()) {
        fail(f.lastError().isValid() ? f : links, err);
        return QList<FileRecord>();
    }
    return out;
}

// ---------------------------------------------------------------------------
// missing files / relink
// ---------------------------------------------------------------------------

int LibraryDb::checkFiles(QString* err, int* changedRows) {
    if (changedRows)
        *changedRows = 0;
    struct Row {
        qint64 id;
        bool wasMissing;
        qint64 size, mtime;
    };
    QList<Row> rows;
    QStringList paths;
    {
        QSqlQuery q(db());
        q.setForwardOnly(true);
        if (!q.exec(QStringLiteral("SELECT id, rel_path, size, mtime, missing FROM files"))) {
            fail(q, err);
            return -1;
        }
        while (q.next()) {
            rows.append({q.value(0).toLongLong(), q.value(4).toInt() != 0, q.value(2).toLongLong(),
                         q.value(3).toLongLong()});
            paths << toAbs(q.value(1).toString());
        }
        if (q.lastError().isValid()) {
            fail(q, err);
            return -1;
        }
    }
    const QList<DiskState> disk = statMany(paths);

    struct Change {
        qint64 id;
        bool missing;
        qint64 size, mtime;
    };
    QList<Change> changes;
    int missing = 0;
    for (int i = 0; i < rows.size(); ++i) {
        const Row& r = rows.at(i);
        const DiskState& s = disk.at(i);
        if (!s.exists)
            ++missing;
        const qint64 size = s.exists ? s.size : r.size;
        const qint64 mtime = s.exists ? s.mtime : r.mtime;
        if (!s.exists != r.wasMissing || size != r.size || mtime != r.mtime)
            changes.append({r.id, !s.exists, size, mtime});
    }
    if (changedRows)
        *changedRows = static_cast<int>(changes.size());
    if (changes.isEmpty())
        return missing;  // nothing to write

    Transaction tx(*this, err);
    if (!tx.ok())
        return -1;
    QSqlQuery up(db());
    if (!prepare(up, QStringLiteral("UPDATE files SET missing=?, size=?, mtime=? WHERE id=?"), err))
        return -1;
    for (const Change& c : std::as_const(changes)) {
        up.addBindValue(c.missing ? 1 : 0);
        up.addBindValue(c.size);
        up.addBindValue(c.mtime);
        up.addBindValue(c.id);
        if (!up.exec()) {
            fail(up, err);
            return -1;
        }
    }
    return tx.commit() ? missing : -1;
}

int LibraryDb::relinkMissing(const QStringList& searchDirsIn, QString* err) {
    struct Miss {
        qint64 id;
        QString name, key;
        qint64 size, mtime;
        bool claimed;
    };
    QList<Miss> miss;
    QSet<QString> tracked;  // lower-case rel paths already in the library
    {
        QSqlQuery q(db());
        if (!q.exec(QStringLiteral("SELECT id, rel_path, name, size, mtime, file_key, missing FROM files"))) {
            fail(q, err);
            return -1;
        }
        while (q.next()) {
            tracked.insert(lowerCase(q.value(1).toString()));
            if (q.value(6).toInt() != 0)
                miss.append({q.value(0).toLongLong(), q.value(2).toString(), q.value(5).toString(),
                             q.value(3).toLongLong(), q.value(4).toLongLong(), false});
        }
    }
    if (miss.isEmpty())
        return 0;

    QStringList dirs = searchDirsIn;
    if (dirs.isEmpty() && !m_root.isEmpty())
        dirs << m_root;
    if (dirs.isEmpty()) {
        setErr(err, QStringLiteral("Choose a folder to search for the missing files."));
        return -1;
    }

    QHash<qint64, QList<int>> bySize;
    for (int i = 0; i < miss.size(); ++i)
        bySize[miss[i].size].append(i);

    QList<Relink> matches;
    for (const QString& dir : dirs) {
        QDirIterator it(dir, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (path.contains(QLatin1String("/.tagnav/"), Qt::CaseInsensitive))
                continue;
            const QFileInfo fi = it.fileInfo();
            const auto cand = bySize.constFind(fi.size());
            if (cand == bySize.constEnd())
                continue;
            const QString rel = toRel(path);
            if (rel.isEmpty() || tracked.contains(lowerCase(rel)))
                continue;

            const qint64 mt = fi.lastModified().toSecsSinceEpoch();
            QString key;
            bool keyLoaded = false;
            for (int idx : cand.value()) {
                Miss& m = miss[idx];
                if (m.claimed)
                    continue;
                bool ok = false;
                if (!m.key.isEmpty()) {
                    if (!keyLoaded) {
                        key = keyFor(path);
                        keyLoaded = true;
                    }
                    ok = !key.isEmpty() && key == m.key;
                }
                if (!ok)
                    ok = fi.fileName().compare(m.name, Qt::CaseInsensitive) == 0 &&
                         qAbs(mt - m.mtime) <= 2;  // FAT stores time in 2 s steps
                if (!ok)
                    continue;
                m.claimed = true;
                tracked.insert(lowerCase(rel));
                matches.append({m.id, rel, fi.size(), mt, key});
                break;
            }
        }
    }
    if (matches.isEmpty())
        return 0;
    return applyRelinks(matches, err) ? static_cast<int>(matches.size()) : -1;
}

bool LibraryDb::applyRelinks(const QList<Relink>& relinks, QString* err) {
    Transaction tx(*this, err);
    if (!tx.ok())
        return false;
    QSqlQuery up(db());
    if (!prepare(up, QStringLiteral("UPDATE files SET rel_path=?, name=?, size=?, mtime=?, "
                                    "file_key=COALESCE(?, file_key), missing=0 WHERE id=?"),
                 err))
        return false;
    for (const Relink& m : relinks) {
        up.addBindValue(m.rel);
        up.addBindValue(fileNameOf(m.rel));
        up.addBindValue(m.size);
        up.addBindValue(m.mtime);
        up.addBindValue(nullableText(m.key));
        up.addBindValue(m.id);
        if (!up.exec())
            return fail(up, err);
    }
    return tx.commit();
}

int LibraryDb::autoRelink(QString* err, bool searchFolders) {
    struct Miss {
        qint64 id;
        QString rel, name, key, oldDir;  // oldDir: absolute parent folder, lower case
        qint64 size, mtime;
        bool claimed = false;
        QList<int> renameCands;  // indexes into `files` (same folder, size, mtime)
    };
    QList<Miss> miss;
    QSet<QString> tracked;  // lower-case rel paths already in the library
    {
        QSqlQuery q(db());
        if (!q.exec(QStringLiteral("SELECT id, rel_path, name, size, mtime, file_key, missing FROM files"))) {
            fail(q, err);
            return -1;
        }
        while (q.next()) {
            const QString rel = q.value(1).toString();
            tracked.insert(lowerCase(rel));
            if (q.value(6).toInt() == 0)
                continue;
            Miss m;
            m.id = q.value(0).toLongLong();
            m.rel = rel;
            m.name = q.value(2).toString();
            m.size = q.value(3).toLongLong();
            m.mtime = q.value(4).toLongLong();
            m.key = q.value(5).toString();
            m.oldDir = lowerCase(QFileInfo(toAbs(rel)).absolutePath());
            miss.append(m);
        }
    }
    if (miss.isEmpty())
        return 0;

    QList<Relink> found;
    auto claim = [&](Miss& m, const QString& abs, const QString& rel, const QFileInfo& fi,
                     const QString& key) {
        m.claimed = true;
        tracked.insert(lowerCase(rel));
        found.append({m.id, rel, fi.size(), fi.lastModified().toSecsSinceEpoch(),
                      key.isEmpty() ? m.key : key});
        Q_UNUSED(abs);
    };

    // 1. Ask Windows where the file with this NTFS file ID is now.
    QHash<QString, QString> volumes;
    bool volumesLoaded = false;
    for (Miss& m : miss) {
        if (m.key.isEmpty())
            continue;
        if (!volumesLoaded) {
            volumes = platform::localVolumes();
            volumesLoaded = true;
        }
        const QString abs = QDir::cleanPath(platform::pathForFileKey(m.key, volumes));
        if (abs.isEmpty() || abs == QLatin1String(".") ||
            abs.contains(QLatin1String("/$Recycle.Bin/"), Qt::CaseInsensitive))
            continue;  // gone, or deleted to the Recycle Bin
        const QFileInfo fi(abs);
        const QString rel = toRel(abs);
        if (!fi.isFile() || rel.isEmpty() || tracked.contains(lowerCase(rel)))
            continue;
        claim(m, abs, rel, fi, m.key);
    }

    // 2. Look around the old location: the nearest folder that still exists.
    QStringList dirs;
    for (const Miss& m : std::as_const(miss)) {
        if (m.claimed || !searchFolders)
            continue;
        QString dir = QFileInfo(toAbs(m.rel)).absolutePath();
        while (!QFileInfo(dir).isDir()) {
            const QString up = QFileInfo(dir).absolutePath();
            if (up == dir)
                break;
            dir = up;
        }
        if (!QFileInfo(dir).isDir())
            continue;
        // Never scan a whole drive automatically for the per-computer library
        // (drive libraries may: their root is the drive and the scan is capped).
        if (m_root.isEmpty() && QDir(dir).isRoot())
            continue;
        if (!m_root.isEmpty() && !pathIsUnder(dir, m_root))
            continue;
        dirs << QDir::cleanPath(dir);
    }
    // Drop folders that lie inside another folder of the list.
    std::sort(dirs.begin(), dirs.end(),
              [](const QString& a, const QString& b) { return a.size() < b.size(); });
    QStringList roots;
    for (const QString& d : std::as_const(dirs)) {
        bool inside = false;
        for (const QString& r : std::as_const(roots))
            if (pathIsUnder(d, r)) {
                inside = true;
                break;
            }
        if (!inside)
            roots << d;
    }

    if (!roots.isEmpty()) {
        QHash<qint64, QList<int>> bySize;
        for (int i = 0; i < miss.size(); ++i)
            if (!miss[i].claimed)
                bySize[miss[i].size].append(i);

        struct Cand {
            QString abs, rel;
            QFileInfo fi;
            bool taken = false;
        };
        QList<Cand> files;  // possible renames, checked after the scan
        constexpr int kMaxScan = 50000;  // keep automatic runs cheap
        int scanned = 0;
        for (const QString& dir : std::as_const(roots)) {
            QDirIterator it(dir, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext() && scanned < kMaxScan) {
                const QString path = it.next();
                ++scanned;
                if (path.contains(QLatin1String("/.tagnav/"), Qt::CaseInsensitive))
                    continue;
                const QFileInfo fi = it.fileInfo();
                const auto cand = bySize.constFind(fi.size());
                if (cand == bySize.constEnd())
                    continue;
                const QString rel = toRel(path);
                if (rel.isEmpty() || tracked.contains(lowerCase(rel)))
                    continue;
                const qint64 mt = fi.lastModified().toSecsSinceEpoch();
                const QString parent = lowerCase(fi.absolutePath());
                QString key;
                bool keyLoaded = false;
                bool matched = false;
                for (int idx : cand.value()) {
                    Miss& m = miss[idx];
                    if (m.claimed)
                        continue;
                    bool ok = false;
                    if (!m.key.isEmpty()) {
                        if (!keyLoaded) {
                            key = keyFor(path);
                            keyLoaded = true;
                        }
                        ok = !key.isEmpty() && key == m.key;
                    }
                    if (!ok)
                        ok = fi.fileName().compare(m.name, Qt::CaseInsensitive) == 0 &&
                             qAbs(mt - m.mtime) <= 2;  // FAT stores time in 2 s steps
                    if (ok) {
                        claim(m, path, rel, fi, key);
                        matched = true;
                        break;
                    }
                }
                if (matched)
                    continue;
                // Same folder, same size and time, other name: probably renamed.
                for (int idx : cand.value()) {
                    Miss& m = miss[idx];
                    if (!m.claimed && m.oldDir == parent && qAbs(mt - m.mtime) <= 2) {
                        if (files.isEmpty() || files.last().abs != path)
                            files.append({path, rel, fi});
                        m.renameCands << static_cast<int>(files.size() - 1);
                    }
                }
            }
        }
        // Accept a rename only when it is unambiguous on both sides.
        QHash<int, int> usage;  // candidate file -> number of missing files wanting it
        for (const Miss& m : std::as_const(miss))
            if (!m.claimed)
                for (int c : m.renameCands)
                    ++usage[c];
        for (Miss& m : miss) {
            if (m.claimed || m.renameCands.size() != 1)
                continue;
            const int c = m.renameCands.first();
            Cand& f = files[c];
            if (f.taken || usage.value(c) != 1 || tracked.contains(lowerCase(f.rel)))
                continue;
            f.taken = true;
            claim(m, f.abs, f.rel, f.fi, keyFor(f.abs));
        }
    }

    if (found.isEmpty())
        return 0;
    return applyRelinks(found, err) ? static_cast<int>(found.size()) : -1;
}

// ---------------------------------------------------------------------------
// JSON export (automatic backups)
// ---------------------------------------------------------------------------

QJsonObject LibraryDb::exportJson(const QString& displayName, QString* err) {
    QJsonObject root;
    const QList<FileRecord> rows = query(QueryParams(), err);
    if (err && !err->isEmpty())
        return root;

    QString uid;
    QSqlQuery q(db());
    if (q.exec(QStringLiteral("SELECT value FROM meta WHERE key='library_uid'")) && q.next())
        uid = q.value(0).toString();

    QJsonArray files;
    for (const FileRecord& r : rows) {
        QJsonObject f;
        f.insert(QStringLiteral("path"), r.relPath);
        f.insert(QStringLiteral("size"), r.size);
        f.insert(QStringLiteral("mtime"), r.mtime);
        f.insert(QStringLiteral("tags"), QJsonArray::fromStringList(r.tags));
        if (r.rating > 0)
            f.insert(QStringLiteral("rating"), r.rating);
        if (!r.note.isEmpty())
            f.insert(QStringLiteral("note"), r.note);
        files.append(f);
    }
    QJsonObject lib;
    lib.insert(QStringLiteral("uid"), uid);
    lib.insert(QStringLiteral("name"), displayName);
    lib.insert(QStringLiteral("pathsAreRelativeToRoot"), !m_root.isEmpty());
    root.insert(QStringLiteral("format"), QStringLiteral("tagnav-export"));
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("exportedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    root.insert(QStringLiteral("library"), lib);
    root.insert(QStringLiteral("files"), files);
    return root;
}

}  // namespace tagnav
