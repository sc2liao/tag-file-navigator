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
                           " missing INTEGER NOT NULL DEFAULT 0)"),
            QStringLiteral("CREATE INDEX IF NOT EXISTS idx_files_name ON files(name COLLATE NOCASE)"),
            QStringLiteral("CREATE TABLE IF NOT EXISTS tags("
                           " id INTEGER PRIMARY KEY AUTOINCREMENT,"
                           " name TEXT NOT NULL UNIQUE COLLATE NOCASE)"),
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
    if (v.value(0).toInt() > kSchemaVersion) {
        setErr(err, QStringLiteral("Library was created by a newer version of Tag Navigator."));
        return false;
    }
    // Future schema upgrades (e.g. adding an FTS5 table) go here, keyed on the version.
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
    return exec(QStringLiteral("DELETE FROM files WHERE id NOT IN (SELECT file_id FROM file_tags)"), err) &&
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

// ---------------------------------------------------------------------------
// reading
// ---------------------------------------------------------------------------

QList<TagInfo> LibraryDb::allTags(QString* err) {
    QList<TagInfo> out;
    QSqlQuery q(db());
    if (!q.exec(QStringLiteral("SELECT t.name, COUNT(ft.file_id) FROM tags t "
                               "LEFT JOIN file_tags ft ON ft.tag_id = t.id "
                               "GROUP BY t.id ORDER BY t.name COLLATE NOCASE"))) {
        fail(q, err);
        return out;
    }
    while (q.next())
        out.append({q.value(0).toString(), q.value(1).toInt()});
    return out;
}

QList<FileRecord> LibraryDb::query(const QueryParams& p, QString* err) {
    QList<FileRecord> out;
    const QStringList tags = normalizeTags(p.tags);
    const QString nameFilter = p.nameFilter.trimmed();

    QString sql = QStringLiteral(
        "SELECT f.id, f.rel_path, f.name, f.size, f.mtime, f.missing, "
        "(SELECT group_concat(t.name, char(31)) FROM file_tags ft "
        " JOIN tags t ON t.id = ft.tag_id WHERE ft.file_id = f.id) "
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
    if (!nameFilter.isEmpty())
        sql += QStringLiteral(" AND f.name LIKE ? ESCAPE '\\'");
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
    if (!nameFilter.isEmpty())
        q.addBindValue(QStringLiteral("%") + escapeLike(nameFilter) + QStringLiteral("%"));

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
        out.append(r);
    }
    return out;
}

// ---------------------------------------------------------------------------
// missing files / relink
// ---------------------------------------------------------------------------

int LibraryDb::checkFiles(QString* err) {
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

    struct Match {
        qint64 id;
        QString abs, rel;
        qint64 size, mtime;
        QString key;
    };
    QList<Match> matches;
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
                matches.append({m.id, path, rel, fi.size(), mt, key});
                break;
            }
        }
    }
    if (matches.isEmpty())
        return 0;

    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return -1;
    }
    QSqlQuery up(d);
    up.prepare(QStringLiteral("UPDATE files SET rel_path=?, name=?, size=?, mtime=?, "
                              "file_key=COALESCE(?, file_key), missing=0 WHERE id=?"));
    for (const Match& m : matches) {
        up.addBindValue(m.rel);
        up.addBindValue(QFileInfo(m.rel).fileName());
        up.addBindValue(m.size);
        up.addBindValue(m.mtime);
        up.addBindValue(nullableText(m.key));
        up.addBindValue(m.id);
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
    return static_cast<int>(matches.size());
}

// ---------------------------------------------------------------------------
// JSON export / import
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

int LibraryDb::importJson(const QJsonObject& doc, QString* err) {
    if (doc.value(QStringLiteral("format")).toString() != QLatin1String("tagnav-export")) {
        setErr(err, QStringLiteral("Not a Tag Navigator export file."));
        return -1;
    }
    if (doc.value(QStringLiteral("version")).toInt() > 1) {
        setErr(err, QStringLiteral("Export file was created by a newer version."));
        return -1;
    }
    QSqlDatabase d = db();
    if (!d.transaction()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        return -1;
    }
    QHash<QString, qint64> cache;
    int count = 0;
    const QJsonArray files = doc.value(QStringLiteral("files")).toArray();
    for (const QJsonValue& v : files) {
        const QJsonObject f = v.toObject();
        const QString rel = QDir::cleanPath(f.value(QStringLiteral("path")).toString());
        const QStringList tags = normalizeTags(
            f.value(QStringLiteral("tags")).toVariant().toStringList());
        if (rel.isEmpty() || rel == QLatin1String(".") || tags.isEmpty())
            continue;
        const QFileInfo fi(toAbs(rel));
        const bool exists = fi.isFile();
        const qint64 size = exists ? fi.size() : f.value(QStringLiteral("size")).toInteger();
        const qint64 mtime = exists ? fi.lastModified().toSecsSinceEpoch()
                                    : f.value(QStringLiteral("mtime")).toInteger();
        const qint64 id = upsertFile(rel, size, mtime, exists ? keyFor(fi.absoluteFilePath()) : QString(),
                                     !exists, err);
        if (id < 0 || !attachTags(id, tags, cache, err)) {
            d.rollback();
            return -1;
        }
        ++count;
    }
    if (!d.commit()) {
        noteError(d.lastError());
        setErr(err, d.lastError().text());
        d.rollback();
        return -1;
    }
    return count;
}

}  // namespace tagnav
