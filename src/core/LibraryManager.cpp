#include "LibraryManager.h"

#include "platform.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace tagnav {

namespace {

QSettings makeSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("TagNavigator"),
                     QStringLiteral("TagNavigator"));
}

// Tokens with this bit set belong to the unfiltered "all tagged files" query.
constexpr quint64 kAllBit = Q_UINT64_C(1) << 63;

bool pathUnder(const QString& path, const QString& dir) {
    if (!path.startsWith(dir, Qt::CaseInsensitive))
        return false;
    return path.size() == dir.size() || dir.endsWith(QLatin1Char('/')) ||
           path.at(dir.size()) == QLatin1Char('/');
}

}  // namespace

LibraryManager::LibraryManager(QObject* parent) : QObject(parent) {
    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(150);
    connect(&m_reloadTimer, &QTimer::timeout, this, &LibraryManager::reload);

    m_backupTimer.setSingleShot(true);
    m_backupTimer.setInterval(3000);
    connect(&m_backupTimer, &QTimer::timeout, this, &LibraryManager::writeBackups);

    m_backupDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                  QStringLiteral("/backups");
}

// ---------------------------------------------------------------------------
// library list
// ---------------------------------------------------------------------------

Library* LibraryManager::createLibrary(const QString& id, const QString& name, const QString& path,
                                       bool enabled) {
    auto* lib = new Library(id, name, path, enabled, this);
    connect(lib, &Library::stateChanged, this, &LibraryManager::onStateChanged);
    connect(lib, &Library::queryFinished, this, &LibraryManager::onQueryFinished);
    connect(lib, &Library::tagsLoaded, this, &LibraryManager::onTagsLoaded);
    connect(lib, &Library::dataChanged, this, &LibraryManager::onDataChanged);
    connect(lib, &Library::message, this, &LibraryManager::message);
    m_libs.append(lib);
    return lib;
}

void LibraryManager::load() {
    QSettings s = makeSettings();
    const int n = s.beginReadArray(QStringLiteral("libraries"));
    for (int i = 0; i < n; ++i) {
        s.setArrayIndex(i);
        Library* lib = createLibrary(s.value(QStringLiteral("id")).toString(),
                                     s.value(QStringLiteral("name")).toString(),
                                     s.value(QStringLiteral("path")).toString(),
                                     s.value(QStringLiteral("enabled"), true).toBool());
        lib->setVolumeSerial(s.value(QStringLiteral("serial")).toString());
    }
    s.endArray();

    m_local = findById(s.value(QStringLiteral("localId")).toString());
    if (!m_local) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(dir);
        m_local = createLibrary(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                QStringLiteral("Local disk"), dir + QStringLiteral("/local.db"), true);
        m_libs.removeAll(m_local);
        m_libs.prepend(m_local);
        saveSettings();
    }

    for (Library* lib : std::as_const(m_libs)) {
        if (lib == m_local && !QFileInfo::exists(lib->dbPath()))
            lib->createDb();
        else
            lib->connectDb(true);
    }
    emit librariesChanged();
}

void LibraryManager::saveSettings() {
    QSettings s = makeSettings();
    s.remove(QStringLiteral("libraries"));
    s.beginWriteArray(QStringLiteral("libraries"));
    for (int i = 0; i < m_libs.size(); ++i) {
        s.setArrayIndex(i);
        const Library* lib = m_libs.at(i);
        s.setValue(QStringLiteral("id"), lib->id());
        s.setValue(QStringLiteral("name"), lib->name());
        s.setValue(QStringLiteral("path"), lib->dbPath());
        s.setValue(QStringLiteral("enabled"), lib->enabled());
        s.setValue(QStringLiteral("serial"), lib->volumeSerial());
    }
    s.endArray();
    s.setValue(QStringLiteral("localId"), m_local ? m_local->id() : QString());
    s.sync();
}

Library* LibraryManager::findById(const QString& id) const {
    for (Library* lib : m_libs)
        if (lib->id() == id)
            return lib;
    return nullptr;
}

Library* LibraryManager::addLibrary(const QString& dbPath, const QString& name, bool create,
                                    QString* err) {
    const QString path = QDir::cleanPath(dbPath);
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->dbPath().compare(path, Qt::CaseInsensitive) == 0) {
            if (err)
                *err = tr("This library is already in the list.");
            return nullptr;
        }
    }
    if (!create) {
        QString verr;
        if (!LibraryDb::validate(path, &verr)) {
            if (err)
                *err = verr;
            return nullptr;
        }
    }
    Library* lib = createLibrary(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                 name.isEmpty() ? QFileInfo(path).completeBaseName() : name, path,
                                 true);
    const QString root = lib->root();
    if (!root.isEmpty())
        lib->setVolumeSerial(platform::volumeSerial(platform::driveRootOf(root)));
    if (create)
        lib->createDb();
    else
        lib->connectDb(true);
    saveSettings();
    emit librariesChanged();
    return lib;
}

Library* LibraryManager::createDriveLibrary(const QString& driveRoot, QString* err) {
    const QString path = QDir::cleanPath(driveRoot + QStringLiteral("/.tagnav/tags.db"));
    const QString name = tr("Drive %1").arg(driveRoot.left(2));
    return addLibrary(path, name, !QFileInfo::exists(path), err);
}

void LibraryManager::removeLibrary(Library* lib) {
    if (!lib || lib == m_local)
        return;
    m_libs.removeAll(lib);
    m_results.remove(lib->id());
    m_tags.remove(lib->id());
    m_allResults.remove(lib->id());
    lib->deleteLater();
    saveSettings();
    emitResults();
    emitTags();
    emitAll();
    emit librariesChanged();
}

Library* LibraryManager::libraryForPath(const QString& absPath) const {
    const QString p = QDir::cleanPath(absPath);
    Library* best = nullptr;
    int bestLen = -1;
    for (Library* lib : m_libs) {
        const QString root = lib->root();
        if (root.isEmpty() || !pathUnder(p, root))
            continue;
        if (root.size() > bestLen) {
            best = lib;
            bestLen = static_cast<int>(root.size());
        }
    }
    return best ? best : m_local;
}

bool LibraryManager::usable(const Library* lib) const {
    return lib && lib->enabled() && (lib->state() == Library::State::Online || lib->isOpening());
}

// ---------------------------------------------------------------------------
// detection of USB disks coming and going
// ---------------------------------------------------------------------------

void LibraryManager::tick() {
    refreshStates(false);
}

void LibraryManager::driveEvent() {
    refreshStates(true);
}

void LibraryManager::refreshStates(bool relocate) {
    for (Library* lib : std::as_const(m_libs)) {
        if (!lib->enabled())
            continue;
        const bool exists = QFileInfo::exists(lib->dbPath());
        if (lib->state() == Library::State::Online) {
            if (!exists)
                lib->goOffline();
        } else if (exists) {
            lib->connectDb();
        } else if (relocate) {
            tryRelocate(lib);
        }
    }
}

void LibraryManager::tryRelocate(Library* lib) {
#ifdef Q_OS_WIN
    const QString root = lib->root();
    const QString serial = lib->volumeSerial();
    if (root.isEmpty() || serial.isEmpty() || root.size() < 3 || root.at(1) != QLatin1Char(':'))
        return;
    const QString rest = root.mid(3);  // folder below the drive root, usually empty
    const QString dbFile = QFileInfo(lib->dbPath()).fileName();
    for (const QFileInfo& drive : QDir::drives()) {
        const QString dr = drive.absoluteFilePath();  // "E:/"
        if (dr.left(2).compare(root.left(2), Qt::CaseInsensitive) == 0)
            continue;
        if (platform::volumeSerial(dr) != serial)
            continue;
        const QString candidate =
            QDir::cleanPath(dr + rest + QStringLiteral("/.tagnav/") + dbFile);
        if (QFileInfo::exists(candidate)) {
            lib->setDbPath(candidate);
            lib->connectDb(true);
            saveSettings();
            emit message(tr("%1 found as drive %2").arg(lib->name(), dr.left(2)));
            return;
        }
    }
#else
    Q_UNUSED(lib);
#endif
}

// ---------------------------------------------------------------------------
// results and tags
// ---------------------------------------------------------------------------

void LibraryManager::setQuery(const QueryParams& params) {
    m_params = params;
    ++m_token;
    m_results.clear();
    bool any = false;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        any = true;
        lib->query(m_token, m_params);
    }
    if (!any)
        emitResults();
}

void LibraryManager::reload() {
    setQuery(m_params);
    queryAll();
    for (Library* lib : std::as_const(m_libs))
        if (lib->state() == Library::State::Online)
            lib->loadTags();
}

void LibraryManager::onStateChanged() {
    auto* lib = qobject_cast<Library*>(sender());
    if (lib && lib->state() == Library::State::Online) {
        if (lib->volumeSerial().isEmpty() && !lib->root().isEmpty()) {
            lib->setVolumeSerial(platform::volumeSerial(platform::driveRootOf(lib->root())));
            saveSettings();
        }
        lib->loadTags();
        lib->query(m_token, m_params);
        queryAll();
    } else if (lib) {
        // Offline or disabled: its files must disappear from the display at once.
        m_results.remove(lib->id());
        m_tags.remove(lib->id());
        m_allResults.remove(lib->id());
        emitResults();
        emitTags();
        emitAll();
    }
    emit librariesChanged();
}

void LibraryManager::onQueryFinished(Library* lib, quint64 token, QList<FileRecord> rows) {
    if (token & kAllBit) {
        if (token != m_allToken || lib->state() != Library::State::Online)
            return;
        m_allResults.insert(lib->id(), rows);
        emitAll();
        return;
    }
    if (token != m_token || lib->state() != Library::State::Online)
        return;  // stale answer or the library went away meanwhile
    m_results.insert(lib->id(), rows);
    emitResults();
}

void LibraryManager::onTagsLoaded(Library* lib, QList<TagInfo> tags) {
    if (lib->state() != Library::State::Online)
        return;
    m_tags.insert(lib->id(), tags);
    emitTags();
}

void LibraryManager::onDataChanged(Library*) {
    m_reloadTimer.start();
    m_backupTimer.start();
}

void LibraryManager::queryAll() {
    m_allToken = (++m_allCounter) | kAllBit;
    bool any = false;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        any = true;
        lib->query(m_allToken, QueryParams());
    }
    if (!any)
        emitAll();
}

void LibraryManager::emitAll() {
    QList<FileRecord> all;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        all += m_allResults.value(lib->id());
    }
    emit allFilesChanged(all);
}

void LibraryManager::emitResults() {
    QList<FileRecord> all;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        all += m_results.value(lib->id());
    }
    emit resultsChanged(all);
}

void LibraryManager::emitTags() {
    // Tags are matched by name (case-insensitive) across libraries.
    QHash<QString, TagInfo> merged;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        for (const TagInfo& t : m_tags.value(lib->id())) {
            const QString key = t.name.toLower();
            auto it = merged.find(key);
            if (it == merged.end())
                merged.insert(key, t);
            else
                it->count += t.count;
        }
    }
    QList<TagInfo> list = merged.values();
    std::sort(list.begin(), list.end(), [](const TagInfo& a, const TagInfo& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    emit tagsChanged(list);
}

QStringList LibraryManager::knownTags() const {
    QHash<QString, QString> names;
    for (Library* lib : m_libs) {
        if (lib->state() != Library::State::Online)
            continue;
        for (const TagInfo& t : m_tags.value(lib->id()))
            names.insert(t.name.toLower(), t.name);
    }
    QStringList out = names.values();
    out.sort(Qt::CaseInsensitive);
    return out;
}

// ---------------------------------------------------------------------------
// edits
// ---------------------------------------------------------------------------

bool LibraryManager::tagFiles(const QStringList& absPaths, const QStringList& tags, QString* err) {
    QHash<Library*, QStringList> groups;
    for (const QString& p : absPaths)
        if (Library* lib = libraryForPath(p))
            groups[lib] << p;

    QStringList unavailable;
    for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
        if (!usable(it.key())) {
            unavailable << it.key()->name();
            continue;
        }
        it.key()->tagFiles(it.value(), tags);
    }
    if (!unavailable.isEmpty()) {
        if (err)
            *err = tr("Not saved, library not available: %1").arg(unavailable.join(QStringLiteral(", ")));
        return false;
    }
    return true;
}

void LibraryManager::untag(const QList<FileRecord>& rows, const QStringList& tags) {
    QHash<QString, QList<qint64>> byLib;
    for (const FileRecord& r : rows)
        byLib[r.libraryId] << r.id;
    for (auto it = byLib.constBegin(); it != byLib.constEnd(); ++it)
        if (Library* lib = findById(it.key()); usable(lib))
            lib->untag(it.value(), tags);
}

void LibraryManager::removeFiles(const QList<FileRecord>& rows) {
    QHash<QString, QList<qint64>> byLib;
    for (const FileRecord& r : rows)
        byLib[r.libraryId] << r.id;
    for (auto it = byLib.constBegin(); it != byLib.constEnd(); ++it)
        if (Library* lib = findById(it.key()); usable(lib))
            lib->removeFiles(it.value());
}

void LibraryManager::checkAll() {
    for (Library* lib : std::as_const(m_libs))
        if (lib->state() == Library::State::Online)
            lib->checkFiles();
}

void LibraryManager::relinkAll(const QStringList& dirs) {
    for (Library* lib : std::as_const(m_libs))
        if (lib->state() == Library::State::Online)
            lib->relinkMissing(dirs);
}

QString LibraryManager::safeFileName(const QString& s) {
    QString out = s;
    out.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    return out.isEmpty() ? QStringLiteral("library") : out;
}

void LibraryManager::exportAll(const QString& dir) {
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        lib->exportJson(dir + QLatin1Char('/') + safeFileName(lib->name()) + QStringLiteral(".tags.json"),
                        false);
    }
}

void LibraryManager::importInto(Library* lib, const QString& file) {
    if (usable(lib))
        lib->importJson(file);
}

void LibraryManager::writeBackups() {
    // The per-computer (non-USB) libraries are not portable by themselves, so keep
    // an automatic JSON copy of them. USB libraries travel with the drive.
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online || !lib->isLocal())
            continue;
        const QString file = m_backupDir + QLatin1Char('/') + safeFileName(lib->name()) +
                             QLatin1Char('-') + lib->id().left(6) + QStringLiteral(".tags.json");
        lib->exportJson(file, true);
    }
}

}  // namespace tagnav
