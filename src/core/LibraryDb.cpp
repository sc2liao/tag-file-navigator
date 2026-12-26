#include "LibraryDb.h"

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

#include <algorithm>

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

QString escapeLike(const QString& s) {
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) {
        if (c == QLatin1Char('\\') || c == QLatin1Char('%') || c == QLatin1Char('_'))
            out += QLatin1Char('\\');
        out += c;
    }
    return out;
}

bool pathUnder(const QString& path, const QString& dir) {
    if (!path.startsWith(dir, Qt::CaseInsensitive))
        return false;
    return path.size() == dir.size() || dir.endsWith(QLatin1Char('/')) ||
           path.at(dir.size()) == QLatin1Char('/');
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
    if (create && !QDir().mkpath(fi.absolutePath())) {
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

    // DELETE journal instead of WAL: no -wal/-shm side files and safer if a USB
    // drive is pulled out. synchronous=FULL so a commit really reaches the disk.
    QString ignored;
    exec(QStringLiteral("PRAGMA journal_mode=DELETE"), &ignored);
    exec(QStringLiteral("PRAGMA synchronous=FULL"), &ignored);
    exec(QStringLiteral("PRAGMA foreign_keys=ON"), &ignored);

    if (!ensureSchema(create, err)) {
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

bool LibraryDb::ensureSchema(bool create, QString* err) {
    if (!create) {
        // Never touch a foreign SQLite file: require our marker row.
        QSqlQuery q(db());
        if (!q.exec(QStringLiteral("SELECT value FROM meta WHERE key='app'")) || !q.next() ||
            q.value(0).toString() != QLatin1String("tagnav")) {
            if (q.lastError().isValid())
                noteError(q.lastError());
            // "no such table" is not a storage error: the file simply is not ours.
            setErr(err, QStringLiteral("This file is not a Tag Navigator library."));
            return false;
        }
    } else {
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
        QSqlDatabase d = db();
        if (!d.transaction()) {
            noteError(d.lastError());
            setErr(err, d.lastError().text());
            return false;
        }
        if (!exec(QStringLiteral("ALTER TABLE tags ADD COLUMN color TEXT NOT NULL DEFAULT ''"), err) ||
            !exec(QStringLiteral("UPDATE meta SET value='2' WHERE key='schema_version'"), err)) {
            d.rollback();
            return false;
        }
        if (!d.commit()) {
            noteError(d.lastError());
            setErr(err, d.lastError().text());
            d.rollback();
            return false;
        }
    }
    if (version < 3) {
        QSqlDatabase d = db();
        if (!d.transaction()) {
            noteError(d.lastError());
            setErr(err, d.lastError().text());
            return false;
        }
        if (!exec(QStringLiteral("ALTER TABLE files ADD COLUMN rating INTEGER NOT NULL DEFAULT 0"), err) ||
            !exec(QStringLiteral("ALTER TABLE files ADD COLUMN note TEXT NOT NULL DEFAULT ''"), err) ||
            !exec(QStringLiteral("UPDATE meta SET value='3' WHERE key='schema_version'"), err)) {
            d.rollback();
            return false;
        }
        if (!d.commit()) {
            noteError(d.lastError());
            setErr(err, d.lastError().text());
            d.rollback();
            return false;
        }
    }
    // Future upgrades (e.g. an FTS5 table) go here as "if (version < 4) ...".
    return true;
}

QString LibraryDb::toRel(const QString& absPath) const {
    const QString a = QDir::cleanPath(absPath);
    if (m_root.isEmpty())
        return a;
    if (!pathUnder(a, m_root))
        return QString();
    QString rel = a.mid(m_root.size());
    while (rel.startsWith(QLatin1Char('/')))
        rel.remove(0, 1);
    return rel;
}

QString LibraryDb::toAbs(const QString& relPath) const {
    if (m_root.isEmpty())
        return relPath;
    return QDir::cleanPath(m_root + QLatin1Char('/') + relPath);
}

QString LibraryDb::keyFor(const QString& absPath) {
    const QString drive = platform::driveRootOf(absPath);
    if (drive.isEmpty())
        return QString();
    auto it = m_stableIds.find(drive);
    if (it == m_stableIds.end())
        it = m_stableIds.insert(drive, platform::hasStableFileIds(drive));
    return it.value() ? platform::fileKey(absPath) : QString();
}

// ---------------------------------------------------------------------------
// writing
// ---------------------------------------------------------------------------

qint64 LibraryDb::upsertFile(const QString& rel, qint64 size, qint64 mtime, const QString& key,
                             bool missing, QString* err) {
    QSqlQuery q(db());
    q.prepare(QStringLiteral(
        "INSERT INTO files(rel_path, name, size, mtime, file_key, missing) VALUES(?,?,?,?,?,?) "
        "ON CONFLICT(rel_path) DO UPDATE SET size=excluded.size, mtime=excluded.mtime, "
        "file_key=COALESCE(excluded.file_key, files.file_key), missing=excluded.missing"));
    q.addBindValue(rel);
    q.addBindValue(QFileInfo(rel).fileName());
    q.addBindValue(size);
    q.addBindValue(mtime);
    q.addBindValue(nullableText(key));
    q.addBindValue(missing ? 1 : 0);
    if (!q.exec()) {
        fail(q, err);
        return -1;
    }
    QSqlQuery s(db());
    s.prepare(QStringLiteral("SELECT id FROM files WHERE rel_path=?"));
    s.addBindValue(rel);
    if (!s.exec() || !s.next()) {
        fail(s, err);
        return -1;
    }
    return s.value(0).toLongLong();
}

bool LibraryDb::attachTags(qint64 fileId, const QStringList& tags, QHash<QString, qint64>& cache,
                           QString* err) {
    QSqlQuery insTag(db()), selTag(db()), link(db());
    insTag.prepare(QStringLiteral("INSERT OR IGNORE INTO tags(name) VALUES(?)"));
    selTag.prepare(QStringLiteral("SELECT id FROM tags WHERE name=?"));
    link.prepare(QStringLiteral("INSERT OR IGNORE INTO file_tags(file_id, tag_id) VALUES(?,?)"));
    for (const QString& tag : tags) {
        const QString key = tag.toLower();
        qint64 id = cache.value(key, 0);
        if (id == 0) {
            insTag.addBindValue(tag);
            if (!insTag.exec())
                return fail(insTag, err);
            selTag.addBindValue(tag);
            if (!selTag.exec() || !selTag.next())
                return fail(selTag, err);
            id = selTag.value(0).toLongLong();
            cache.insert(key, id);
        }
        link.addBindValue(fileId);
        link.addBindValue(id);
        if (!link.exec())
            return fail(link, err);
    }
    return true;
}

bool LibraryDb::cleanupOrphans(QString* err) {
    // A file is kept while it has a tag, a rating or a note.
    return exec(QStringLiteral("DELETE FROM files WHERE rating=0 AND note='' AND "
                               "id NOT IN (SELECT file_id FROM file_tags)"), err) &&
           exec(QStringLiteral("DELETE FROM tags WHERE id NOT IN (SELECT tag_id FROM file_tags)"), err);
}

bool LibraryDb::addTags(const QStringList& absPaths, const QStringList& tagsIn, QString* err) {
    const QStringList tags = normalizeTags(tagsIn);
    if (tags.isEmpty()) {
        setErr(err, QStringLiteral("No tags given."));
        return false;
    }
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return false;
    }
    QHash<QString, qint64> cache;
    for (const QString& abs : absPaths) {
        const QString rel = toRel(abs);
        const QFileInfo fi(abs);
        if (rel.isEmpty() || !fi.isFile())
            continue;  // outside this library or not a regular file
        const qint64 id = upsertFile(rel, fi.size(), fi.lastModified().toSecsSinceEpoch(),
                                     keyFor(abs), false, err);
        if (id < 0 || !attachTags(id, tags, cache, err)) {
            d.rollback();
            return false;
        }
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return false;
    }
    return true;
}

bool LibraryDb::removeTags(const QList<qint64>& fileIds, const QStringList& tagsIn, QString* err) {
    const QStringList tags = normalizeTags(tagsIn);
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return false;
    }
    QSqlQuery q(d);
    q.prepare(QStringLiteral("DELETE FROM file_tags WHERE file_id=? AND "
                             "tag_id IN (SELECT id FROM tags WHERE name=?)"));
    for (qint64 id : fileIds) {
        for (const QString& t : tags) {
            q.addBindValue(id);
            q.addBindValue(t);
            if (!q.exec()) {
                fail(q, err);
                d.rollback();
                return false;
            }
        }
    }
    if (!cleanupOrphans(err)) {
        d.rollback();
        return false;
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return false;
    }
    return true;
}

bool LibraryDb::removeFiles(const QList<qint64>& fileIds, QString* err) {
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return false;
    }
    QSqlQuery q(d);
    q.prepare(QStringLiteral("DELETE FROM files WHERE id=?"));
    for (qint64 id : fileIds) {
        q.addBindValue(id);
        if (!q.exec()) {
            fail(q, err);
            d.rollback();
            return false;
        }
    }
    if (!cleanupOrphans(err)) {
        d.rollback();
        return false;
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return false;
    }
    return true;
}

int LibraryDb::relocate(const QList<QPair<qint64, QString>>& moves, QString* err) {
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return -1;
    }
    QSqlQuery drop(d), up(d);
    drop.prepare(QStringLiteral("DELETE FROM files WHERE rel_path=? AND id<>?"));
    up.prepare(QStringLiteral("UPDATE files SET rel_path=?, name=?, size=?, mtime=?, "
                              "file_key=COALESCE(?, file_key), missing=? WHERE id=?"));
    int count = 0;
    for (const auto& m : moves) {
        const QString abs = QDir::cleanPath(m.second);
        const QString rel = toRel(abs);
        if (rel.isEmpty())
            continue;  // outside this library: the caller moves it to another library
        const QFileInfo fi(abs);
        drop.addBindValue(rel);
        drop.addBindValue(m.first);
        if (!drop.exec()) {
            fail(drop, err);
            d.rollback();
            return -1;
        }
        up.addBindValue(rel);
        up.addBindValue(fi.fileName());
        up.addBindValue(fi.isFile() ? fi.size() : qint64(0));
        up.addBindValue(fi.isFile() ? fi.lastModified().toSecsSinceEpoch() : qint64(0));
        up.addBindValue(nullableText(fi.isFile() ? keyFor(abs) : QString()));
        up.addBindValue(fi.isFile() ? 0 : 1);
        up.addBindValue(m.first);
        if (!up.exec()) {
            fail(up, err);
            d.rollback();
            return -1;
        }
        count += up.numRowsAffected() > 0 ? 1 : 0;
    }
    if (!cleanupOrphans(err)) {
        d.rollback();
        return -1;
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return -1;
    }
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
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return -1;
    }
    QSqlQuery up(d);
    up.prepare(QStringLiteral("UPDATE files SET %1=? WHERE rel_path=? AND %1 IS NOT ?")
                   .arg(QLatin1String(column)));
    const bool clearing = value.toString().isEmpty() || value.toString() == QLatin1String("0");
    int count = 0;
    for (const QString& abs : absPaths) {
        const QString rel = toRel(QDir::cleanPath(abs));
        if (rel.isEmpty())
            continue;  // outside this library
        const QFileInfo fi(abs);
        if (!clearing && fi.isFile()) {
            // Make sure there is a row (an untracked file gets one).
            if (upsertFile(rel, fi.size(), fi.lastModified().toSecsSinceEpoch(), keyFor(abs),
                           false, err) < 0) {
                d.rollback();
                return -1;
            }
        }
        up.addBindValue(value);
        up.addBindValue(rel);
        up.addBindValue(value);
        if (!up.exec()) {
            fail(up, err);
            d.rollback();
            return -1;
        }
        count += up.numRowsAffected() > 0 ? 1 : 0;
    }
    if (!cleanupOrphans(err)) {
        d.rollback();
        return -1;
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return -1;
    }
    return count;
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
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return -1;
    }
    auto abort = [&](const QSqlQuery& q) {
        fail(q, err);
        d.rollback();
        return -1;
    };

    const qint64 fromId = tagId(from, err);
    if (fromId <= 0) {
        d.rollback();
        return fromId == 0 ? 0 : -1;  // not in this library: nothing to do
    }
    QSqlQuery cnt(d);
    cnt.prepare(QStringLiteral("SELECT COUNT(*) FROM file_tags WHERE tag_id=?"));
    cnt.addBindValue(fromId);
    if (!cnt.exec() || !cnt.next())
        return abort(cnt);
    const int files = cnt.value(0).toInt();

    const qint64 toId = tagId(to, err);
    if (toId < 0) {
        d.rollback();
        return -1;
    }
    if (toId == 0 || toId == fromId) {
        // New name, or the same tag spelled differently: just rename it.
        QSqlQuery up(d);
        up.prepare(QStringLiteral("UPDATE tags SET name=? WHERE id=?"));
        up.addBindValue(to);
        up.addBindValue(fromId);
        if (!up.exec())
            return abort(up);
    } else {
        // Merge into the existing tag, then drop the old one (its links cascade).
        QSqlQuery move(d), drop(d), adopt(d);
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
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return -1;
    }
    return files;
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
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return -1;
    }
    const qint64 id = tagId(name, err);
    if (id <= 0) {
        d.rollback();
        return id == 0 ? 0 : -1;
    }
    QSqlQuery cnt(d), drop(d);
    cnt.prepare(QStringLiteral("SELECT COUNT(*) FROM file_tags WHERE tag_id=?"));
    cnt.addBindValue(id);
    if (!cnt.exec() || !cnt.next()) {
        fail(cnt, err);
        d.rollback();
        return -1;
    }
    const int files = cnt.value(0).toInt();
    drop.prepare(QStringLiteral("DELETE FROM tags WHERE id=?"));
    drop.addBindValue(id);
    if (!drop.exec()) {
        fail(drop, err);
        d.rollback();
        return -1;
    }
    if (!cleanupOrphans(err)) {  // files left without any tag are not kept
        d.rollback();
        return -1;
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return -1;
    }
    return files;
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
    QList<FileRecord> out;
    const QStringList tags = normalizeTags(p.tags);
    const QStringList excluded = normalizeTags(p.excludeTags);
    const QString nameFilter = p.nameFilter.trimmed();

    QString sql = QStringLiteral(
        "SELECT f.id, f.rel_path, f.name, f.size, f.mtime, f.missing, "
        "(SELECT group_concat(t.name, char(31)) FROM file_tags ft "
        " JOIN tags t ON t.id = ft.tag_id WHERE ft.file_id = f.id), "
        "f.rating, f.note "
        "FROM files f WHERE 1=1");
    if (!tags.isEmpty()) {
        const QStringList marks(tags.size(), QStringLiteral("?"));
        sql += QStringLiteral(" AND f.id IN (SELECT ft.file_id FROM file_tags ft "
                              "JOIN tags t ON t.id = ft.tag_id WHERE t.name IN (%1)")
                   .arg(marks.join(QLatin1Char(',')));
        sql += (p.mode == MatchMode::All)
                   ? QStringLiteral(" GROUP BY ft.file_id HAVING COUNT(DISTINCT t.id) = ?)")
                   : QStringLiteral(")");
    }
    if (!excluded.isEmpty()) {
        const QStringList marks(excluded.size(), QStringLiteral("?"));
        sql += QStringLiteral(" AND f.id NOT IN (SELECT ft.file_id FROM file_tags ft "
                              "JOIN tags t ON t.id = ft.tag_id WHERE t.name IN (%1))")
                   .arg(marks.join(QLatin1Char(',')));
    }
    if (!nameFilter.isEmpty())
        sql += QStringLiteral(" AND (f.name LIKE ? ESCAPE '\\' OR f.note LIKE ? ESCAPE '\\')");
    if (p.minRating > 0)
        sql += QStringLiteral(" AND f.rating >= ?");
    sql += QStringLiteral(" ORDER BY f.name COLLATE NOCASE");

    QSqlQuery q(db());
    q.setForwardOnly(true);
    if (!q.prepare(sql)) {
        fail(q, err);
        return out;
    }
    for (const QString& t : tags)
        q.addBindValue(t);
    if (!tags.isEmpty() && p.mode == MatchMode::All)
        q.addBindValue(static_cast<int>(tags.size()));
    for (const QString& t : excluded)
        q.addBindValue(t);
    if (!nameFilter.isEmpty()) {
        const QString like = QStringLiteral("%") + escapeLike(nameFilter) + QStringLiteral("%");
        q.addBindValue(like);
        q.addBindValue(like);
    }
    if (p.minRating > 0)
        q.addBindValue(p.minRating);

    if (!q.exec()) {
        fail(q, err);
        return out;
    }
    while (q.next()) {
        FileRecord r;
        r.id = q.value(0).toLongLong();
        r.relPath = q.value(1).toString();
        r.absPath = toAbs(r.relPath);
        r.name = q.value(2).toString();
        r.size = q.value(3).toLongLong();
        r.mtime = q.value(4).toLongLong();
        r.missing = q.value(5).toInt() != 0;
        const QString tagText = q.value(6).toString();
        if (!tagText.isEmpty())
            r.tags = tagText.split(QChar(31), Qt::SkipEmptyParts);
        r.tags.sort(Qt::CaseInsensitive);
        r.rating = q.value(7).toInt();
        r.note = q.value(8).toString();
        out.append(r);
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
        bool exists;
        qint64 newSize, newMtime;
    };
    QList<Row> rows;
    {
        QSqlQuery q(db());
        if (!q.exec(QStringLiteral("SELECT id, rel_path, size, mtime, missing FROM files"))) {
            fail(q, err);
            return -1;
        }
        while (q.next()) {
            Row r{};
            r.id = q.value(0).toLongLong();
            const QFileInfo fi(toAbs(q.value(1).toString()));
            r.exists = fi.isFile();
            r.size = q.value(2).toLongLong();
            r.mtime = q.value(3).toLongLong();
            r.wasMissing = q.value(4).toInt() != 0;
            r.newSize = r.exists ? fi.size() : r.size;
            r.newMtime = r.exists ? fi.lastModified().toSecsSinceEpoch() : r.mtime;
            rows.append(r);
        }
    }
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return -1;
    }
    QSqlQuery up(d);
    up.prepare(QStringLiteral("UPDATE files SET missing=?, size=?, mtime=? WHERE id=?"));
    int missing = 0;
    for (const Row& r : rows) {
        if (!r.exists)
            ++missing;
        const bool changed = (!r.exists != r.wasMissing) || r.newSize != r.size || r.newMtime != r.mtime;
        if (!changed)
            continue;
        if (changedRows)
            ++*changedRows;
        up.addBindValue(r.exists ? 0 : 1);
        up.addBindValue(r.newSize);
        up.addBindValue(r.newMtime);
        up.addBindValue(r.id);
        if (!up.exec()) {
            fail(up, err);
            d.rollback();
            return -1;
        }
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return -1;
    }
    return missing;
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
            tracked.insert(q.value(1).toString().toLower());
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
            if (rel.isEmpty() || tracked.contains(rel.toLower()))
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
                tracked.insert(rel.toLower());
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
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return false;
    }
    QSqlQuery up(d);
    up.prepare(QStringLiteral("UPDATE files SET rel_path=?, name=?, size=?, mtime=?, "
                              "file_key=COALESCE(?, file_key), missing=0 WHERE id=?"));
    for (const Relink& m : relinks) {
        up.addBindValue(m.rel);
        up.addBindValue(QFileInfo(m.rel).fileName());
        up.addBindValue(m.size);
        up.addBindValue(m.mtime);
        up.addBindValue(nullableText(m.key));
        up.addBindValue(m.id);
        if (!up.exec()) {
            fail(up, err);
            d.rollback();
            return false;
        }
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return false;
    }
    return true;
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
            tracked.insert(rel.toLower());
            if (q.value(6).toInt() == 0)
                continue;
            Miss m;
            m.id = q.value(0).toLongLong();
            m.rel = rel;
            m.name = q.value(2).toString();
            m.size = q.value(3).toLongLong();
            m.mtime = q.value(4).toLongLong();
            m.key = q.value(5).toString();
            m.oldDir = QFileInfo(toAbs(rel)).absolutePath().toLower();
            miss.append(m);
        }
    }
    if (miss.isEmpty())
        return 0;

    QList<Relink> found;
    auto claim = [&](Miss& m, const QString& abs, const QString& rel, const QFileInfo& fi,
                     const QString& key) {
        m.claimed = true;
        tracked.insert(rel.toLower());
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
        if (!fi.isFile() || rel.isEmpty() || tracked.contains(rel.toLower()))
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
        if (!m_root.isEmpty() && !pathUnder(dir, m_root))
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
            if (pathUnder(d, r)) {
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
                if (rel.isEmpty() || tracked.contains(rel.toLower()))
                    continue;
                const qint64 mt = fi.lastModified().toSecsSinceEpoch();
                const QString parent = fi.absolutePath().toLower();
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
            if (f.taken || usage.value(c) != 1 || tracked.contains(f.rel.toLower()))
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
