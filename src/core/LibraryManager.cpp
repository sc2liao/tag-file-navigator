#include "LibraryManager.h"

#include "QueryFilter.h"
#include "appsettings.h"
#include "pathutil.h"
#include "platform.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace tagnav {

namespace {

constexpr int kBackupDays = 7;  // daily copies kept next to each backup

}  // namespace

LibraryManager::LibraryManager(QObject* parent) : QObject(parent) {
    // Edits arrive in bursts: read a changed library again once they settle.
    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(150);
    connect(&m_reloadTimer, &QTimer::timeout, this, &LibraryManager::reloadChanged);

    // Answers of several libraries close together make one update of the window.
    m_publishTimer.setSingleShot(true);
    m_publishTimer.setInterval(20);
    connect(&m_publishTimer, &QTimer::timeout, this, &LibraryManager::publish);

    // Not restarted by later changes: a busy session still gets a backup every 10 min.
    m_backupTimer.setSingleShot(true);
    m_backupTimer.setInterval(10 * 60 * 1000);
    connect(&m_backupTimer, &QTimer::timeout, this, &LibraryManager::writeBackups);

    // Safety net for files moved in Explorer while the app is open in the background.
    m_maintainTimer.setInterval(10 * 60 * 1000);
    connect(&m_maintainTimer, &QTimer::timeout, this, [this] { maintainAll(false); });
    m_maintainTimer.start();

    m_backupDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                  QStringLiteral("/backups");
}

LibraryManager::~LibraryManager() {
    // Posted before the libraries are destroyed: each worker finishes the export
    // before it closes its database (see Library::~Library).
    flushBackups();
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
    connect(lib, &Library::busyChanged, this, [this] { emit busyChanged(isBusy()); });
    m_libs.append(lib);
    return lib;
}

bool LibraryManager::isBusy() const {
    for (const Library* lib : m_libs)
        if (lib->isBusy())
            return true;
    return false;
}

void LibraryManager::load() {
    QSettings s = appSettings();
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
    QSettings s = appSettings();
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
    // "Create" on an existing, non-empty file (the save dialog asked to replace
    // it) must not turn someone else's database into a library: it has to be ours.
    const QFileInfo existing(path);
    if (!create || (existing.exists() && existing.size() > 0)) {
        QString verr;
        if (!LibraryDb::validate(path, &verr)) {
            if (err)
                *err = create ? tr("This file already exists and is not a Tag Navigator library. "
                                   "Choose another file name.")
                              : verr;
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
    m_tags.remove(lib->id());
    m_allResults.remove(lib->id());
    m_loadToken.remove(lib->id());
    m_backupDue.remove(lib->id());
    lib->deleteLater();
    saveSettings();
    m_rowsDirty = m_tagsDirty = true;
    publish();
    emit librariesChanged();
    emit busyChanged(isBusy());
}

Library* LibraryManager::libraryForPath(const QString& absPath) const {
    const QString p = QDir::cleanPath(absPath);
    Library* best = nullptr;
    int bestLen = -1;
    for (Library* lib : m_libs) {
        const QString root = lib->root();
        if (root.isEmpty() || !pathIsUnder(p, root))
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
    emitResults(allRows());
}

void LibraryManager::loadLibrary(Library* lib) {
    const quint64 token = ++m_tokenCounter;
    m_loadToken.insert(lib->id(), token);
    lib->query(token, QueryParams());
    lib->loadTags();
}

void LibraryManager::reload() {
    m_changed.clear();
    bool any = false;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        any = true;
        loadLibrary(lib);
    }
    if (!any) {
        m_rowsDirty = m_tagsDirty = true;
        publish();
    }
}

void LibraryManager::reloadChanged() {
    const QSet<QString> changed = std::exchange(m_changed, {});
    for (Library* lib : std::as_const(m_libs))
        if (changed.contains(lib->id()) && lib->state() == Library::State::Online)
            loadLibrary(lib);
}

void LibraryManager::onStateChanged() {
    auto* lib = qobject_cast<Library*>(sender());
    if (lib && lib->state() == Library::State::Online) {
        if (lib->volumeSerial().isEmpty() && !lib->root().isEmpty()) {
            lib->setVolumeSerial(platform::volumeSerial(platform::driveRootOf(lib->root())));
            saveSettings();
        }
        loadLibrary(lib);
        // A library (re)connected: files may have been moved meanwhile.
        QTimer::singleShot(3000, lib, [lib] {
            if (lib->state() == Library::State::Online)
                lib->autoMaintain(false);
        });
    } else if (lib) {
        // Offline or disabled: its files must disappear from the display at once.
        m_tags.remove(lib->id());
        m_allResults.remove(lib->id());
        m_loadToken.remove(lib->id());  // an answer still on its way is dropped
        m_rowsDirty = m_tagsDirty = true;
        publish();
    }
    emit librariesChanged();
}

void LibraryManager::onQueryFinished(Library* lib, quint64 token, QList<FileRecord> rows) {
    if (lib->state() != Library::State::Online || m_loadToken.value(lib->id()) != token)
        return;  // stale answer, or the library went away meanwhile
    m_allResults.insert(lib->id(), rows);
    m_rowsDirty = true;
    schedulePublish();
}

void LibraryManager::onTagsLoaded(Library* lib, QList<TagInfo> tags) {
    if (lib->state() != Library::State::Online)
        return;
    m_tags.insert(lib->id(), tags);
    m_tagsDirty = true;
    schedulePublish();
}

void LibraryManager::onDataChanged(Library* lib) {
    m_changed.insert(lib->id());
    m_reloadTimer.start();
    if (lib->isLocal()) {
        m_backupDue.insert(lib->id());
        if (!m_backupTimer.isActive())
            m_backupTimer.start();
    }
}

void LibraryManager::schedulePublish() {
    if (!m_publishTimer.isActive())
        m_publishTimer.start();
}

void LibraryManager::publish() {
    m_publishTimer.stop();
    if (m_rowsDirty) {
        m_rowsDirty = false;
        const QList<FileRecord> all = allRows();
        emit allFilesChanged(all);
        emitResults(all);
    }
    if (m_tagsDirty) {
        m_tagsDirty = false;
        emit tagsChanged(mergedTags());
    }
}

QList<FileRecord> LibraryManager::allRows() const {
    QList<const QList<FileRecord>*> parts;
    qsizetype total = 0;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        const auto it = m_allResults.constFind(lib->id());
        if (it == m_allResults.constEnd() || it->isEmpty())
            continue;
        parts << &it.value();
        total += it->size();
    }
    if (parts.size() == 1)
        return *parts.first();  // shared, not copied
    QList<FileRecord> all;
    all.reserve(total);
    for (const QList<FileRecord>* p : std::as_const(parts))
        all += *p;
    return all;
}

void LibraryManager::emitResults(const QList<FileRecord>& all) {
    const QueryFilter filter(m_params);
    if (filter.matchesAll()) {
        emit resultsChanged(all);
        return;
    }
    QList<FileRecord> rows;
    for (const FileRecord& r : all)
        if (filter.matches(r))
            rows.append(r);
    emit resultsChanged(rows);
}

QList<TagInfo> LibraryManager::mergedTags() const {
    // Tags are matched by name (case-insensitive) across libraries.
    QHash<QString, TagInfo> merged;
    for (Library* lib : std::as_const(m_libs)) {
        if (lib->state() != Library::State::Online)
            continue;
        for (const TagInfo& t : m_tags.value(lib->id())) {
            const QString key = t.name.toLower();
            auto it = merged.find(key);
            if (it == merged.end()) {
                merged.insert(key, t);
            } else {
                it->count += t.count;
                if (it->color.isEmpty())
                    it->color = t.color;  // the first library that has a colour wins
            }
        }
    }
    QList<TagInfo> list = merged.values();
    std::sort(list.begin(), list.end(), [](const TagInfo& a, const TagInfo& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return list;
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

bool LibraryManager::forEachLibrary(const QStringList& absPaths,
                                    const std::function<void(Library*, const QStringList&)>& apply,
                                    QString* err) {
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
        apply(it.key(), it.value());
    }
    if (unavailable.isEmpty())
        return true;
    if (err)
        *err = tr("Not saved, library not available: %1").arg(unavailable.join(QStringLiteral(", ")));
    return false;
}

bool LibraryManager::tagFiles(const QStringList& absPaths, const QStringList& tags, QString* err) {
    return forEachLibrary(
        absPaths, [&tags](Library* lib, const QStringList& paths) { lib->tagFiles(paths, tags); }, err);
}

bool LibraryManager::setRating(const QStringList& absPaths, int rating, QString* err) {
    return forEachLibrary(
        absPaths, [rating](Library* lib, const QStringList& paths) { lib->setRating(paths, rating); }, err);
}

bool LibraryManager::setNote(const QStringList& absPaths, const QString& note, QString* err) {
    return forEachLibrary(
        absPaths, [&note](Library* lib, const QStringList& paths) { lib->setNote(paths, note); }, err);
}

QList<FileMeta> LibraryManager::metaUnder(const QStringList& pathsIn) const {
    QList<FileMeta> out;
    QStringList paths;
    for (const QString& p : pathsIn)
        paths << QDir::cleanPath(p);
    for (auto it = m_allResults.constBegin(); it != m_allResults.constEnd(); ++it) {
        for (const FileRecord& r : it.value()) {
            if (r.rating == 0 && r.note.isEmpty())
                continue;
            const QString& path = r.absPath;
            for (const QString& p : std::as_const(paths)) {
                if (pathIsUnder(path, p)) {
                    out.append({path, r.rating, r.note});
                    break;
                }
            }
        }
    }
    return out;
}

void LibraryManager::restoreMeta(const QList<FileMeta>& metas) {
    // Grouped by value. Values that set something go first, clears last, so a
    // file is never dropped (no tag, rating or note) between two steps.
    QMap<int, QStringList> ratings;
    QHash<QString, QStringList> notes;
    for (const FileMeta& m : metas) {
        ratings[m.rating] << m.path;
        notes[m.note] << m.path;
    }
    QStringList errors;
    auto note = [&](bool ok, const QString& err) {
        if (!ok && !errors.contains(err))
            errors << err;
    };
    QString err;
    for (auto it = ratings.constBegin(); it != ratings.constEnd(); ++it)
        if (it.key() > 0)
            note(setRating(it.value(), it.key(), &err), err);
    for (auto it = notes.constBegin(); it != notes.constEnd(); ++it)
        if (!it.key().isEmpty())
            note(setNote(it.value(), it.key(), &err), err);
    if (ratings.contains(0))
        note(setRating(ratings.value(0), 0, &err), err);
    if (notes.contains(QString()))
        note(setNote(notes.value(QString()), QString(), &err), err);
    if (!errors.isEmpty())
        emit message(errors.join(QStringLiteral("; ")));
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

void LibraryManager::pathsMoved(const QList<QPair<QString, QString>>& movesIn, bool copied) {
    QList<QPair<QString, QString>> moves;
    for (const auto& m : movesIn)
        moves.append({QDir::cleanPath(m.first), QDir::cleanPath(m.second)});
    if (moves.isEmpty())
        return;

    QHash<Library*, QList<QPair<qint64, QString>>> relocations;  // same library: keep the row
    QHash<QString, QStringList> adds;                             // tag list -> new paths
    QHash<QString, QStringList> addTags;                          // tag list key -> tags
    QList<FileRecord> removals;                                   // moved to another library
    QList<FileMeta> metas;                                        // ratings/notes that go along
    QStringList unavailable;                                      // target libraries offline

    for (auto it = m_allResults.constBegin(); it != m_allResults.constEnd(); ++it) {
        Library* src = findById(it.key());
        if (!src || src->state() != Library::State::Online)
            continue;
        for (const FileRecord& r : it.value()) {
            const QString& path = r.absPath;
            int best = -1;  // longest matching old path wins (folder merges post children too)
            for (int i = 0; i < moves.size(); ++i)
                if (pathIsUnder(path, moves[i].first) &&
                    (best < 0 || moves[i].first.size() > moves[best].first.size()))
                    best = i;
            if (best < 0)
                continue;
            const QString newPath =
                QDir::cleanPath(moves[best].second + path.mid(moves[best].first.size()));
            Library* dst = libraryForPath(newPath);
            if (!copied && dst == src) {
                relocations[src].append({r.id, newPath});
                continue;
            }
            if (!usable(dst)) {
                // Keep the old row (it shows as missing) rather than losing the tags.
                if (dst && !unavailable.contains(dst->name()))
                    unavailable << dst->name();
                continue;
            }
            if (!r.tags.isEmpty()) {
                const QString key = lowerCase(r.tags.join(QChar(31)));
                adds[key] << newPath;
                addTags.insert(key, r.tags);
            }
            if (r.rating > 0 || !r.note.isEmpty())
                metas.append({newPath, r.rating, r.note});
            if (!copied)
                removals << r;
        }
    }

    for (auto it = relocations.constBegin(); it != relocations.constEnd(); ++it)
        it.key()->relocate(it.value());

    for (auto it = adds.constBegin(); it != adds.constEnd(); ++it)
        tagFiles(it.value(), addTags.value(it.key()), nullptr);
    if (!metas.isEmpty())
        restoreMeta(metas);
    if (!removals.isEmpty())
        removeFiles(removals);
    if (!unavailable.isEmpty())
        emit message(tr("Some tags were not moved, library not available: %1")
                         .arg(unavailable.join(QStringLiteral(", "))));
}

void LibraryManager::pathsDeleted(const QStringList& pathsIn) {
    QStringList paths;
    for (const QString& p : pathsIn)
        paths << QDir::cleanPath(p);
    if (paths.isEmpty())
        return;
    QList<FileRecord> gone;
    for (auto it = m_allResults.constBegin(); it != m_allResults.constEnd(); ++it) {
        for (const FileRecord& r : it.value()) {
            for (const QString& p : std::as_const(paths)) {
                if (pathIsUnder(r.absPath, p)) {
                    gone << r;
                    break;
                }
            }
        }
    }
    if (!gone.isEmpty())
        removeFiles(gone);
}

void LibraryManager::restoreTags(const QList<QPair<QString, QStringList>>& pathTags) {
    QHash<QString, QStringList> paths;  // tag list key -> files
    QHash<QString, QStringList> tags;   // tag list key -> tags
    for (const auto& pt : pathTags) {
        if (pt.second.isEmpty())
            continue;
        const QString key = lowerCase(pt.second.join(QChar(31)));
        paths[key] << pt.first;
        tags.insert(key, pt.second);
    }
    QStringList errors;
    for (auto it = paths.constBegin(); it != paths.constEnd(); ++it) {
        QString err;
        if (!tagFiles(it.value(), tags.value(it.key()), &err) && !errors.contains(err))
            errors << err;
    }
    if (!errors.isEmpty())
        emit message(errors.join(QStringLiteral("; ")));
}

void LibraryManager::removeTagsByPath(const QList<QPair<QString, QStringList>>& pathTags) {
    QHash<QString, const FileRecord*> byPath;
    for (auto it = m_allResults.constBegin(); it != m_allResults.constEnd(); ++it)
        for (const FileRecord& r : it.value())
            byPath.insert(lowerCase(r.absPath), &r);

    QHash<QString, QList<FileRecord>> rows;  // tag list key -> records
    QHash<QString, QStringList> tags;
    for (const auto& pt : pathTags) {
        const FileRecord* r = byPath.value(lowerCase(QDir::cleanPath(pt.first)), nullptr);
        if (!r || pt.second.isEmpty())
            continue;
        const QString key = lowerCase(pt.second.join(QChar(31)));
        rows[key] << *r;
        tags.insert(key, pt.second);
    }
    for (auto it = rows.constBegin(); it != rows.constEnd(); ++it)
        untag(it.value(), tags.value(it.key()));
}

QList<QPair<QString, QStringList>> LibraryManager::tagsUnder(const QStringList& pathsIn) const {
    QList<QPair<QString, QStringList>> out;
    QStringList paths;
    for (const QString& p : pathsIn)
        paths << QDir::cleanPath(p);
    for (auto it = m_allResults.constBegin(); it != m_allResults.constEnd(); ++it) {
        for (const FileRecord& r : it.value()) {
            for (const QString& p : std::as_const(paths)) {
                if (pathIsUnder(r.absPath, p)) {
                    out.append({r.absPath, r.tags});
                    break;
                }
            }
        }
    }
    return out;
}

QStringList LibraryManager::offlineNames() const {
    QStringList out;
    for (const Library* lib : m_libs)
        if (lib->enabled() && lib->state() != Library::State::Online)
            out << lib->name();
    return out;
}

QStringList LibraryManager::renameTag(const QString& from, const QString& to) {
    for (Library* lib : std::as_const(m_libs))
        if (lib->state() == Library::State::Online)
            lib->renameTag(from, to);
    return offlineNames();
}

QStringList LibraryManager::deleteTag(const QString& name) {
    for (Library* lib : std::as_const(m_libs))
        if (lib->state() == Library::State::Online)
            lib->deleteTag(name);
    return offlineNames();
}

QStringList LibraryManager::setTagColor(const QString& name, const QString& color) {
    for (Library* lib : std::as_const(m_libs))
        if (lib->state() == Library::State::Online)
            lib->setTagColor(name, color);
    return offlineNames();
}

void LibraryManager::checkAll() {
    maintainAll(true);
}

void LibraryManager::maintainAll(bool verbose) {
    m_lastMaintain = QDateTime::currentMSecsSinceEpoch();
    for (Library* lib : std::as_const(m_libs))
        if (lib->state() == Library::State::Online)
            lib->autoMaintain(verbose);
}

void LibraryManager::maintainSoon() {
    if (QDateTime::currentMSecsSinceEpoch() - m_lastMaintain < 2 * 60 * 1000)
        return;
    maintainAll(false);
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

QString LibraryManager::backupFileFor(const Library* lib) const {
    return m_backupDir + QLatin1Char('/') + safeFileName(lib->name()) + QLatin1Char('-') +
           lib->id().left(6) + QStringLiteral(".tags.json");
}

void LibraryManager::writeBackups() {
    // The per-computer (non-USB) libraries are not portable by themselves, so keep
    // an automatic JSON copy of them. USB libraries travel with the drive.
    for (Library* lib : std::as_const(m_libs)) {
        if (!m_backupDue.contains(lib->id()) || lib->state() != Library::State::Online ||
            !lib->isLocal())
            continue;
        lib->exportJson(backupFileFor(lib), true, kBackupDays);
        m_backupDue.remove(lib->id());
    }
}

void LibraryManager::flushBackups() {
    m_backupTimer.stop();
    writeBackups();
}

}  // namespace tagnav
