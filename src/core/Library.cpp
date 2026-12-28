#include "Library.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

namespace tagnav {

namespace {

// Before a backup "<name>.tags.json" is replaced, it is kept as
// "<name>-yyyy-MM-dd.tags.json" (its own date), so the last version of each day
// survives; only the newest `keep` of these copies stay. A mistake noticed later
// can then still be looked up in the copy of a day before.
void keepDailyCopy(const QString& file, int keep) {
    const QString suffix = QStringLiteral(".tags.json");
    const QFileInfo fi(file);
    if (!fi.isFile() || !file.endsWith(suffix))
        return;
    const QString base = file.left(file.size() - suffix.size());
    const QString dated = base + QLatin1Char('-') +
                          fi.lastModified().toString(QStringLiteral("yyyy-MM-dd")) + suffix;
    QFile::remove(dated);
    QFile::copy(file, dated);
    const QDir dir = fi.absoluteDir();
    const QString prefix = QFileInfo(base).fileName() + QLatin1Char('-');
    QStringList copies;  // "<prefix>yyyy-MM-dd.tags.json"
    for (const QString& name : dir.entryList({prefix + QLatin1Char('*') + suffix}, QDir::Files, QDir::Name))
        if (name.size() == prefix.size() + 10 + suffix.size())
            copies << name;
    while (copies.size() > keep)
        QFile::remove(dir.filePath(copies.takeFirst()));  // oldest first (names sort by date)
}

}  // namespace

// ---------------------------------------------------------------------------
// LibraryWorker (runs on the library's thread)
// ---------------------------------------------------------------------------

LibraryWorker::LibraryWorker(const QString& connectionName, const QString& libraryId,
                             const QString& dbPath)
    : m_db(connectionName), m_libId(libraryId), m_path(dbPath) {}

LibraryWorker::~LibraryWorker() {
    m_db.close();
}

void LibraryWorker::setPath(const QString& path) {
    m_path = path;
}

void LibraryWorker::open(bool create) {
    QString err;
    const bool ok = m_db.open(m_path, create, &err);
    emit opened(ok, err);
}

void LibraryWorker::closeDb() {
    m_db.close();
}

bool LibraryWorker::guard() {
    // Cheap safety net: if the drive vanished without any error having been
    // seen yet, notice it here before touching the database.
    if (!m_db.isOpen() || !QFileInfo::exists(m_db.path())) {
        m_db.close();
        emit ioFailed(QStringLiteral("Library is not reachable"));
        return false;
    }
    return true;
}

void LibraryWorker::fail(const QString& err) {
    if (m_db.ioError()) {
        m_db.close();
        emit ioFailed(err);
    } else {
        emit info(err);
    }
}

void LibraryWorker::query(quint64 token, QueryParams params, QString libraryName) {
    if (!guard())
        return;
    QString err;
    QList<FileRecord> rows = m_db.query(params, &err);
    if (!err.isEmpty()) {
        fail(err);
        return;
    }
    // Filled in here, not on the UI thread: that would copy every row there.
    for (FileRecord& r : rows) {
        r.libraryId = m_libId;
        r.libraryName = libraryName;
    }
    emit queryDone(token, rows);
}

void LibraryWorker::loadTags() {
    if (!guard())
        return;
    QString err;
    const QList<TagInfo> tags = m_db.allTags(&err);
    if (!err.isEmpty()) {
        fail(err);
        return;
    }
    emit tagsDone(tags);
}

void LibraryWorker::tagFiles(QStringList paths, QStringList tags) {
    if (!guard()) {
        emit info(QStringLiteral("Could not save tags: library is offline."));
        return;
    }
    QString err;
    if (!m_db.addTags(paths, tags, &err)) {
        fail(err);
        return;
    }
    emit changed();
}

void LibraryWorker::untag(QList<qint64> ids, QStringList tags) {
    if (!guard())
        return;
    QString err;
    if (!m_db.removeTags(ids, tags, &err)) {
        fail(err);
        return;
    }
    emit changed();
}

void LibraryWorker::removeFiles(QList<qint64> ids) {
    if (!guard())
        return;
    QString err;
    if (!m_db.removeFiles(ids, &err)) {
        fail(err);
        return;
    }
    emit changed();
}

void LibraryWorker::relocate(QList<QPair<qint64, QString>> moves) {
    if (!guard())
        return;
    QString err;
    if (m_db.relocate(moves, &err) < 0) {
        fail(err);
        return;
    }
    emit changed();
}

void LibraryWorker::relinkMissing(QStringList dirs) {
    if (!guard())
        return;
    QString err;
    const int n = m_db.relinkMissing(dirs, &err);
    if (n < 0) {
        fail(err);
        return;
    }
    emit info(QStringLiteral("Re-linked %1 file(s)").arg(n));
    if (n > 0)
        emit changed();
}

void LibraryWorker::renameTag(QString from, QString to) {
    if (!guard())
        return;
    QString err;
    const int n = m_db.renameTag(from, to, &err);
    if (n < 0) {
        fail(err);
        return;
    }
    if (n > 0)
        emit changed();
}

void LibraryWorker::deleteTag(QString name) {
    if (!guard())
        return;
    QString err;
    const int n = m_db.deleteTag(name, &err);
    if (n < 0) {
        fail(err);
        return;
    }
    if (n > 0)
        emit changed();
}

void LibraryWorker::setTagColor(QString name, QString color) {
    if (!guard())
        return;
    QString err;
    const int n = m_db.setTagColor(name, color, &err);
    if (n < 0) {
        fail(err);
        return;
    }
    if (n > 0)
        emit changed();
}

void LibraryWorker::setRating(QStringList paths, int rating) {
    if (!guard()) {
        emit info(QStringLiteral("Could not save the rating: library is offline."));
        return;
    }
    QString err;
    const int n = m_db.setRating(paths, rating, &err);
    if (n < 0) {
        fail(err);
        return;
    }
    if (n > 0)
        emit changed();
}

void LibraryWorker::setNote(QStringList paths, QString note) {
    if (!guard()) {
        emit info(QStringLiteral("Could not save the note: library is offline."));
        return;
    }
    QString err;
    const int n = m_db.setNote(paths, note, &err);
    if (n < 0) {
        fail(err);
        return;
    }
    if (n > 0)
        emit changed();
}

void LibraryWorker::autoMaintain(bool verbose) {
    if (!guard())
        return;
    QString err;
    int changedRows = 0;
    const int missing = m_db.checkFiles(&err, &changedRows);
    if (missing < 0) {
        fail(err);
        return;
    }
    int relinked = 0;
    if (missing > 0) {
        // The file-id lookup is instant and always runs. The folder search reads
        // directories, so for files that are simply gone it is not repeated every
        // time: only when the missing files changed, after 30 min, or on request.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const bool search = verbose || changedRows > 0 || missing != m_lastSearchedMissing ||
                            now - m_lastFolderSearch > 30 * 60 * 1000;
        if (search) {
            m_lastSearchedMissing = missing;
            m_lastFolderSearch = now;
        }
        relinked = m_db.autoRelink(&err, search);
        if (relinked < 0) {
            fail(err);
            return;
        }
    }
    if (relinked > 0)
        emit info(QStringLiteral("found %1 moved or renamed file(s) again, tags kept").arg(relinked));
    if (verbose)
        emit info(QStringLiteral("%1 file(s) missing").arg(missing - relinked));
    if (changedRows > 0 || relinked > 0)
        emit changed();
}

void LibraryWorker::exportTo(QString file, QString displayName, bool silent, int keepDays) {
    if (!guard())
        return;
    QString err;
    const QJsonObject doc = m_db.exportJson(displayName, &err);
    if (!err.isEmpty()) {
        fail(err);
        return;
    }
    QDir().mkpath(QFileInfo(file).absolutePath());
    if (keepDays > 0)
        keepDailyCopy(file, keepDays);
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly)) {
        emit info(QStringLiteral("Cannot write %1: %2").arg(file, out.errorString()));
        return;
    }
    out.write(QJsonDocument(doc).toJson(QJsonDocument::Indented));
    if (!out.commit()) {
        emit info(QStringLiteral("Cannot write %1: %2").arg(file, out.errorString()));
        return;
    }
    if (!silent)
        emit info(QStringLiteral("Exported %1").arg(QDir::toNativeSeparators(file)));
}

// ---------------------------------------------------------------------------
// Library (UI thread)
// ---------------------------------------------------------------------------

Library::Library(const QString& id, const QString& name, const QString& dbPath, bool enabled,
                 QObject* parent)
    : QObject(parent),
      m_id(id),
      m_name(name),
      m_dbPath(QDir::cleanPath(dbPath)),
      m_enabled(enabled),
      m_state(enabled ? State::Offline : State::Disabled) {
    m_worker = new LibraryWorker(QStringLiteral("tagnav_") + m_id, m_id, m_dbPath);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &LibraryWorker::opened, this, &Library::onOpened);
    connect(m_worker, &LibraryWorker::ioFailed, this, &Library::onIoFailed);
    connect(m_worker, &LibraryWorker::info, this, [this](const QString& text) {
        emit message(QStringLiteral("%1: %2").arg(m_name, text));
    });
    connect(m_worker, &LibraryWorker::changed, this, [this] { emit dataChanged(this); });
    connect(m_worker, &LibraryWorker::queryDone, this,
            [this](quint64 token, QList<FileRecord> rows) { emit queryFinished(this, token, rows); });
    connect(m_worker, &LibraryWorker::tagsDone, this,
            [this](QList<TagInfo> tags) { emit tagsLoaded(this, tags); });
    m_thread.start();
}

Library::~Library() {
    if (m_thread.isRunning()) {
        LibraryWorker* w = m_worker;
        QMetaObject::invokeMethod(
            w,
            [w] {
                w->closeDb();  // the connection must be closed on its own thread
                QThread::currentThread()->quit();
            },
            Qt::QueuedConnection);
        // A local library may still write its backup (posted just before); a USB
        // drive may hang: do not freeze the application on exit for long.
        if (!m_thread.wait(isLocal() ? 20000 : 3000)) {
            m_thread.terminate();
            m_thread.wait();
        }
    }
}

QString Library::root() const {
    return LibraryDb::rootForDbPath(m_dbPath);
}

QString Library::stateName(State s) {
    switch (s) {
    case State::Online:
        return QStringLiteral("Online");
    case State::Offline:
        return QStringLiteral("Offline");
    case State::Disabled:
        return QStringLiteral("Disabled");
    }
    return QString();
}

void Library::setState(State s) {
    if (m_state == s)
        return;
    m_state = s;
    emit stateChanged();
}

void Library::setDbPath(const QString& path) {
    m_dbPath = QDir::cleanPath(path);
    m_broken = false;
    post([w = m_worker, p = m_dbPath] { w->setPath(p); });
}

void Library::setEnabled(bool enabled) {
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    if (!enabled) {
        post([w = m_worker] { w->closeDb(); });
        setState(State::Disabled);
    } else {
        setState(State::Offline);
        connectDb(true);
    }
}

void Library::createDb() {
    if (!m_enabled || m_opening)
        return;
    m_opening = true;
    post([w = m_worker] { w->open(true); });
}

void Library::connectDb(bool force) {
    if (!m_enabled || m_state == State::Online || m_opening)
        return;
    if (m_broken && !force)
        return;
    m_opening = true;
    m_broken = false;
    post([w = m_worker] { w->open(false); });
}

void Library::goOffline() {
    if (m_state != State::Online)
        return;
    post([w = m_worker] { w->closeDb(); });
    setState(State::Offline);
    emit message(QStringLiteral("%1 disconnected").arg(m_name));
}

void Library::onOpened(bool ok, QString error) {
    m_opening = false;
    if (!m_enabled) {
        post([w = m_worker] { w->closeDb(); });
        return;
    }
    if (ok) {
        m_lastError.clear();
        m_broken = false;
        setState(State::Online);
        emit message(QStringLiteral("%1 connected").arg(m_name));
    } else {
        m_lastError = error;
        // A missing file is normal (drive not plugged in). A file that exists
        // but cannot be opened will not get better by retrying every few seconds.
        m_broken = QFileInfo::exists(m_dbPath);
        setState(State::Offline);
        if (m_broken)
            emit message(QStringLiteral("%1: %2").arg(m_name, error));
    }
}

void Library::onIoFailed(QString text) {
    if (m_state != State::Online)
        return;
    m_lastError = text;
    setState(State::Offline);
    emit message(QStringLiteral("%1 disconnected").arg(m_name));
}

void Library::query(quint64 token, const QueryParams& params) {
    post([w = m_worker, token, params, name = m_name] { w->query(token, params, name); });
}

void Library::loadTags() {
    post([w = m_worker] { w->loadTags(); });
}

void Library::tagFiles(const QStringList& absPaths, const QStringList& tags) {
    post([w = m_worker, absPaths, tags] { w->tagFiles(absPaths, tags); });
}

void Library::untag(const QList<qint64>& ids, const QStringList& tags) {
    post([w = m_worker, ids, tags] { w->untag(ids, tags); });
}

void Library::removeFiles(const QList<qint64>& ids) {
    post([w = m_worker, ids] { w->removeFiles(ids); });
}

void Library::relocate(const QList<QPair<qint64, QString>>& moves) {
    post([w = m_worker, moves] { w->relocate(moves); });
}

void Library::relinkMissing(const QStringList& dirs) {
    post([w = m_worker, dirs] { w->relinkMissing(dirs); });
}

void Library::renameTag(const QString& from, const QString& to) {
    post([w = m_worker, from, to] { w->renameTag(from, to); });
}

void Library::deleteTag(const QString& name) {
    post([w = m_worker, name] { w->deleteTag(name); });
}

void Library::setTagColor(const QString& name, const QString& color) {
    post([w = m_worker, name, color] { w->setTagColor(name, color); });
}

void Library::setRating(const QStringList& absPaths, int rating) {
    post([w = m_worker, absPaths, rating] { w->setRating(absPaths, rating); });
}

void Library::setNote(const QStringList& absPaths, const QString& note) {
    post([w = m_worker, absPaths, note] { w->setNote(absPaths, note); });
}

void Library::autoMaintain(bool verbose) {
    post([w = m_worker, verbose] { w->autoMaintain(verbose); });
}

void Library::exportJson(const QString& file, bool silent, int keepDays) {
    post([w = m_worker, file, name = m_name, silent, keepDays] { w->exportTo(file, name, silent, keepDays); });
}


}  // namespace tagnav
